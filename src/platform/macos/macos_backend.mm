#ifdef __APPLE__

#include "platform/macos/macos_backend.hpp"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#include <utility>

// ============================================================================
// ARC / MRC Compatibility Helpers
// ============================================================================

#if __has_feature(objc_arc)
#define VMONI_OBJC_BRIDGE(T, x) ((__bridge T)(x))
#define VMONI_OBJC_RETAINED_PTR(x) ((__bridge_retained void *)(x))
#define VMONI_OBJC_RELEASE(x)                                                                                          \
    do {                                                                                                               \
        (void)(x);                                                                                                     \
    } while (0)
#else
#define VMONI_OBJC_BRIDGE(T, x) ((T)(x))
#define VMONI_OBJC_RETAINED_PTR(x) ((void *)[(x) retain])
#define VMONI_OBJC_RELEASE(x) [(x) release]
#endif

static inline void vmoni_release_retained_ptr(void *&ptr) {
    if (ptr != nullptr) {
#if __has_feature(objc_arc)
        id obj = (__bridge_transfer id)ptr;
        (void)obj;
#else
        [(id)ptr release];
#endif
        ptr = nullptr;
    }
}

// ============================================================================
// Private CoreGraphics CGVirtualDisplay Interface Declarations (macOS 12+)
// Resolved dynamically at runtime via NSClassFromString to avoid private SDK
// linker dependencies.
// ============================================================================

@interface CGVirtualDisplayMode : NSObject
@property(readonly, nonatomic) unsigned int width;
@property(readonly, nonatomic) unsigned int height;
@property(readonly, nonatomic) double refreshRate;
- (instancetype)initWithWidth:(unsigned int)width height:(unsigned int)height refreshRate:(double)refreshRate;
@end

@interface CGVirtualDisplaySettings : NSObject
@property(nonatomic) unsigned int hiDPI;
@property(retain, nonatomic) NSArray<CGVirtualDisplayMode *> *modes;
@end

@interface CGVirtualDisplayDescriptor : NSObject
@property(retain, nonatomic) dispatch_queue_t queue;
@property(retain, nonatomic) NSString *name;
@property(nonatomic) unsigned int maxPixelsWide;
@property(nonatomic) unsigned int maxPixelsHigh;
@property(nonatomic) CGSize sizeInMillimeters;
@property(nonatomic) unsigned int productID;
@property(nonatomic) unsigned int vendorID;
@property(nonatomic) unsigned int serialNum;
@property(copy, nonatomic) void (^terminationHandler)(id, id);
@end

@interface CGVirtualDisplay : NSObject
@property(readonly, nonatomic) CGDirectDisplayID displayID;
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)settings;
@end

// ============================================================================
// Dynamic CoreMedia / CoreVideo Symbol Bridge (avoids hard-linking CoreMedia
// and CoreVideo when ScreenCaptureKit already loads them into the process).
// ============================================================================

namespace {

using CMSampleBufferGetImageBufferFn = void *(*)(CMSampleBufferRef);
using CVPixelBufferGetIOSurfaceFn = IOSurfaceRef (*)(void *);

IOSurfaceRef extract_iosurface_from_sample_buffer(CMSampleBufferRef sample_buffer) {
    if (sample_buffer == nullptr) {
        return nullptr;
    }
    static auto get_image_buf =
        reinterpret_cast<CMSampleBufferGetImageBufferFn>(dlsym(RTLD_DEFAULT, "CMSampleBufferGetImageBuffer"));
    static auto get_iosurface =
        reinterpret_cast<CVPixelBufferGetIOSurfaceFn>(dlsym(RTLD_DEFAULT, "CVPixelBufferGetIOSurface"));

    if (get_image_buf == nullptr || get_iosurface == nullptr) {
        return nullptr;
    }
    void *pixel_buf = get_image_buf(sample_buffer);
    if (pixel_buf == nullptr) {
        return nullptr;
    }
    return get_iosurface(pixel_buf);
}

int64_t steady_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

// ============================================================================
// ScreenCaptureKit Stream Output Delegate
// ============================================================================

namespace vmoni::macos {

struct MacOSCaptureSession {
    DisplayId display_id;
    CGDirectDisplayID cg_display_id = kCGNullDirectDisplay;
    void *metal_device = nullptr; // Retained id<MTLDevice>
    void *stream_obj = nullptr;   // Retained SCStream*
    void *delegate_obj = nullptr; // Retained VMoniSCStreamDelegate*
    dispatch_queue_t capture_queue = nullptr;

    // Latest-frame GPU mailbox (zero-copy IOSurface -> MTLTexture).
    mutable std::mutex mailbox_mutex;
    void *latest_metal_texture = nullptr; // Retained id<MTLTexture>
    CapturedFrame latest_frame;
    bool has_frame = false;
    uint64_t frame_counter = 0;

    ~MacOSCaptureSession() {
        {
            std::lock_guard<std::mutex> lock(mailbox_mutex);
            vmoni_release_retained_ptr(latest_metal_texture);
        }
        vmoni_release_retained_ptr(stream_obj);
        vmoni_release_retained_ptr(delegate_obj);
        vmoni_release_retained_ptr(metal_device);
#if !__has_feature(objc_arc)
        if (capture_queue != nullptr) {
            dispatch_release(capture_queue);
            capture_queue = nullptr;
        }
#endif
    }
};

} // namespace vmoni::macos

API_AVAILABLE(macos(12.3))
@interface VMoniSCStreamDelegate : NSObject <SCStreamOutput, SCStreamDelegate> {
    std::weak_ptr<vmoni::macos::MacOSCaptureSession> _session;
}
- (instancetype)initWithSession:(std::weak_ptr<vmoni::macos::MacOSCaptureSession>)session;
@end

API_AVAILABLE(macos(12.3))
@implementation VMoniSCStreamDelegate

- (instancetype)initWithSession:(std::weak_ptr<vmoni::macos::MacOSCaptureSession>)session {
    self = [super init];
    if (self != nil) {
        _session = std::move(session);
    }
    return self;
}

- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
    (void)stream;
    if (type != SCStreamOutputTypeScreen) {
        return;
    }

    auto session = _session.lock();
    if (!session) {
        return;
    }

    IOSurfaceRef surface = extract_iosurface_from_sample_buffer(sampleBuffer);
    if (surface == nullptr) {
        return;
    }

    const uint32_t width = static_cast<uint32_t>(IOSurfaceGetWidth(surface));
    const uint32_t height = static_cast<uint32_t>(IOSurfaceGetHeight(surface));
    const uint32_t stride = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(surface));
    if (width == 0 || height == 0) {
        return;
    }

    id<MTLDevice> device = VMONI_OBJC_BRIDGE(id<MTLDevice>, session->metal_device);
    if (device == nil) {
        return;
    }

    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                    width:width
                                                                                   height:height
                                                                                mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeShared;

    // Zero-copy GPU texture backed directly by the ScreenCaptureKit IOSurface.
    id<MTLTexture> texture = [device newTextureWithDescriptor:desc iosurface:surface plane:0];
    if (texture == nil) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(session->mailbox_mutex);
        // Latest-frame mailbox policy: replace any older unconsumed texture.
        vmoni_release_retained_ptr(session->latest_metal_texture);
#if __has_feature(objc_arc)
        session->latest_metal_texture = (__bridge_retained void *)texture;
#else
        // newTextureWithDescriptor: returns +1 retained object in MRC.
        session->latest_metal_texture = (void *)texture;
#endif
        session->latest_frame.width = width;
        session->latest_frame.height = height;
        session->latest_frame.stride = stride;
        session->latest_frame.frame_index = ++session->frame_counter;
        session->latest_frame.timestamp_ns = steady_now_ns();
        session->latest_frame.handle_type = vmoni::GpuHandleType::MetalTexture;
        session->latest_frame.native_texture = session->latest_metal_texture;
        session->latest_frame.dma_buf_fd = -1;
        session->has_frame = true;
    }
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    (void)stream;
    (void)error;
}

@end

namespace vmoni::macos {

// ============================================================================
// MacOSSharedState
// ============================================================================

std::optional<CGDirectDisplayID> MacOSSharedState::get_cg_display_id(const DisplayId &id) const {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end() || it->second.display_id == kCGNullDirectDisplay) {
        return std::nullopt;
    }
    return it->second.display_id;
}

std::optional<CGRect> MacOSSharedState::get_display_bounds(const DisplayId &id) const {
    const auto cg_id = get_cg_display_id(id);
    if (!cg_id.has_value()) {
        return std::nullopt;
    }
    return CGDisplayBounds(*cg_id);
}

// ============================================================================
// MacOSVirtualDisplay (CGVirtualDisplay + CoreGraphics Display Configuration)
// ============================================================================

MacOSVirtualDisplay::MacOSVirtualDisplay(std::shared_ptr<MacOSSharedState> state) : state_(std::move(state)) {}

MacOSVirtualDisplay::~MacOSVirtualDisplay() { (void)destroy_all_displays(); }

std::string MacOSVirtualDisplay::backend_name() const { return "macOS CGVirtualDisplay + ScreenCaptureKit (Metal)"; }

std::vector<PreflightCheck> MacOSVirtualDisplay::run_preflight() {
    std::vector<PreflightCheck> checks;

    @autoreleasepool {
        // 1. Screen Recording permission (required for ScreenCaptureKit).
        const bool screen_ok = CGPreflightScreenCaptureAccess();
        checks.push_back(PreflightCheck{
            .name = "macOS Screen Recording Permission",
            .passed = screen_ok,
            .required = true,
            .message = screen_ok ? "Screen Recording access is granted."
                                 : "Screen Recording permission is required to capture virtual displays.",
            .action_hint =
                screen_ok ? ""
                          : "Open System Settings > Privacy & Security > Screen Recording and enable v-moni "
                            "(open 'x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture').",
        });

        // 2. Accessibility permission (required for CGEventPost & AXUIElement window placement).
        const bool ax_ok = AXIsProcessTrusted();
        checks.push_back(PreflightCheck{
            .name = "macOS Accessibility Permission",
            .passed = ax_ok,
            .required = true,
            .message =
                ax_ok ? "Accessibility access is granted for input injection and window placement."
                      : "Accessibility permission is required to send mouse/keyboard events and position app windows.",
            .action_hint =
                ax_ok ? ""
                      : "Open System Settings > Privacy & Security > Accessibility and enable v-moni "
                        "(open 'x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility').",
        });

        // 3. CGVirtualDisplay private API availability (macOS 12+).
        const bool cgvd_ok = (NSClassFromString(@"CGVirtualDisplay") != Nil) &&
                             (NSClassFromString(@"CGVirtualDisplayDescriptor") != Nil) &&
                             (NSClassFromString(@"CGVirtualDisplaySettings") != Nil) &&
                             (NSClassFromString(@"CGVirtualDisplayMode") != Nil);
        checks.push_back(PreflightCheck{
            .name = "CoreGraphics CGVirtualDisplay API",
            .passed = cgvd_ok,
            .required = true,
            .message = cgvd_ok ? "CGVirtualDisplay runtime classes are available."
                               : "CGVirtualDisplay classes were not found on this macOS version.",
            .action_hint = cgvd_ok ? "" : "Requires macOS 12.0 (Monterey) or later.",
        });

        // 4. Metal GPU availability.
        id<MTLDevice> mtl = MTLCreateSystemDefaultDevice();
        const bool metal_ok = (mtl != nil);
        VMONI_OBJC_RELEASE(mtl);
        checks.push_back(PreflightCheck{
            .name = "Metal GPU Acceleration",
            .passed = metal_ok,
            .required = true,
            .message = metal_ok ? "Metal default GPU device is available." : "No Metal-capable GPU device detected.",
            .action_hint = metal_ok ? "" : "Ensure v-moni is running on a Metal-compatible Mac.",
        });
    }

    return checks;
}

Result<DisplayInfo> MacOSVirtualDisplay::create_display(const DisplayConfig &config) {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (state_->displays.contains(config.id)) {
        return Result<DisplayInfo>::err("Display already exists: " + config.id);
    }

    @autoreleasepool {
        Class desc_cls = NSClassFromString(@"CGVirtualDisplayDescriptor");
        Class settings_cls = NSClassFromString(@"CGVirtualDisplaySettings");
        Class mode_cls = NSClassFromString(@"CGVirtualDisplayMode");
        Class display_cls = NSClassFromString(@"CGVirtualDisplay");

        if (desc_cls == Nil || settings_cls == Nil || mode_cls == Nil || display_cls == Nil) {
            return Result<DisplayInfo>::err(
                "CGVirtualDisplay API is unavailable on this macOS version (requires macOS 12+)");
        }

        const uint32_t serial = state_->next_serial++;
        const float scale = std::max(1.0f, config.resolution.scale);
        const bool hidpi = scale > 1.01f;
        const unsigned int native_w =
            static_cast<unsigned int>(std::lround(static_cast<double>(config.resolution.width) * (hidpi ? 2.0 : 1.0)));
        const unsigned int native_h =
            static_cast<unsigned int>(std::lround(static_cast<double>(config.resolution.height) * (hidpi ? 2.0 : 1.0)));

        CGVirtualDisplayDescriptor *desc = [[desc_cls alloc] init];
        desc.queue = dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
        desc.name = [NSString stringWithUTF8String:(config.name.empty() ? config.id : config.name).c_str()];
        desc.maxPixelsWide = std::max(native_w, 7680U);
        desc.maxPixelsHigh = std::max(native_h, 4320U);
        // Approximate 96 DPI physical size in millimeters.
        desc.sizeInMillimeters = CGSizeMake(static_cast<double>(config.resolution.width) * 25.4 / 96.0,
                                            static_cast<double>(config.resolution.height) * 25.4 / 96.0);
        desc.vendorID = 0x564D; // 'VM'
        desc.productID = 0x0100;
        desc.serialNum = serial;

        CGVirtualDisplay *vdisp = [[display_cls alloc] initWithDescriptor:desc];
        VMONI_OBJC_RELEASE(desc);
        if (vdisp == nil) {
            return Result<DisplayInfo>::err("Failed to initialize CGVirtualDisplay instance");
        }

        CGVirtualDisplaySettings *settings = [[settings_cls alloc] init];
        settings.hiDPI = hidpi ? 1 : 0;

        NSMutableArray *modes = [NSMutableArray array];
        CGVirtualDisplayMode *primary_mode =
            [[mode_cls alloc] initWithWidth:config.resolution.width
                                     height:config.resolution.height
                                refreshRate:static_cast<double>(config.resolution.refresh_hz)];
        [modes addObject:primary_mode];
        VMONI_OBJC_RELEASE(primary_mode);

        if (hidpi) {
            CGVirtualDisplayMode *scaled_mode =
                [[mode_cls alloc] initWithWidth:native_w
                                         height:native_h
                                    refreshRate:static_cast<double>(config.resolution.refresh_hz)];
            [modes addObject:scaled_mode];
            VMONI_OBJC_RELEASE(scaled_mode);
        }
        settings.modes = modes;

        const BOOL applied = [vdisp applySettings:settings];
        VMONI_OBJC_RELEASE(settings);
        if (!applied) {
            VMONI_OBJC_RELEASE(vdisp);
            return Result<DisplayInfo>::err("CGVirtualDisplay applySettings failed");
        }

        const CGDirectDisplayID cg_id = vdisp.displayID;
        MacOSDisplayRecord rec;
        rec.info.config = config;
        rec.info.state = DisplayState::Running;
        rec.info.native_handle = "CGDirectDisplayID:" + std::to_string(cg_id);
        rec.info.status_message = "Active virtual display (ID " + std::to_string(cg_id) + ")";
        rec.display_id = cg_id;
        rec.serial_number = serial;
#if __has_feature(objc_arc)
        rec.virtual_display_obj = (__bridge_retained void *)vdisp;
#else
        // vdisp was created via alloc/init (+1 retained).
        rec.virtual_display_obj = (void *)vdisp;
#endif

        state_->displays.emplace(config.id, rec);

        if (config.temporary_primary) {
            DisplayInfo info_copy = rec.info;
            state_->mutex.unlock();
            auto prim_res = set_temporary_primary(config.id, true);
            state_->mutex.lock();
            if (prim_res.is_err()) {
                auto it = state_->displays.find(config.id);
                if (it != state_->displays.end()) {
                    it->second.info.status_message += " (primary switch warning: " + prim_res.error() + ")";
                    info_copy = it->second.info;
                }
            }
            return Result<DisplayInfo>::ok(info_copy);
        }

        return Result<DisplayInfo>::ok(rec.info);
    }
}

Result<DisplayInfo> MacOSVirtualDisplay::update_resolution(const DisplayId &id, const Resolution &res) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<DisplayInfo>::err("Display not found: " + id);
    }

    @autoreleasepool {
        Class settings_cls = NSClassFromString(@"CGVirtualDisplaySettings");
        Class mode_cls = NSClassFromString(@"CGVirtualDisplayMode");
        if (settings_cls == Nil || mode_cls == Nil || it->second.virtual_display_obj == nullptr) {
            return Result<DisplayInfo>::err("Virtual display handle is invalid");
        }

        CGVirtualDisplay *vdisp = VMONI_OBJC_BRIDGE(CGVirtualDisplay *, it->second.virtual_display_obj);
        const bool hidpi = res.scale > 1.01f;

        CGVirtualDisplaySettings *settings = [[settings_cls alloc] init];
        settings.hiDPI = hidpi ? 1 : 0;

        NSMutableArray *modes = [NSMutableArray array];
        CGVirtualDisplayMode *mode = [[mode_cls alloc] initWithWidth:res.width
                                                              height:res.height
                                                         refreshRate:static_cast<double>(res.refresh_hz)];
        [modes addObject:mode];
        VMONI_OBJC_RELEASE(mode);

        if (hidpi) {
            CGVirtualDisplayMode *hi_mode = [[mode_cls alloc] initWithWidth:res.width * 2
                                                                     height:res.height * 2
                                                                refreshRate:static_cast<double>(res.refresh_hz)];
            [modes addObject:hi_mode];
            VMONI_OBJC_RELEASE(hi_mode);
        }
        settings.modes = modes;

        const BOOL ok = [vdisp applySettings:settings];
        VMONI_OBJC_RELEASE(settings);
        if (!ok) {
            return Result<DisplayInfo>::err("Failed to apply updated CGVirtualDisplaySettings");
        }

        it->second.info.config.resolution = res;
        it->second.info.status_message = "Resolution updated to " + std::to_string(res.width) + "x" +
                                         std::to_string(res.height) + "@" + std::to_string(res.refresh_hz) + "Hz";
        return Result<DisplayInfo>::ok(it->second.info);
    }
}

Result<void> MacOSVirtualDisplay::destroy_display(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Display not found: " + id);
    }

    if (state_->temporary_primary_id.has_value() && *state_->temporary_primary_id == id) {
        (void)restore_primary_display_locked();
    }

    @autoreleasepool {
        // Releasing CGVirtualDisplay immediately unplugs the virtual display in CoreGraphics.
        vmoni_release_retained_ptr(it->second.virtual_display_obj);
    }
    state_->displays.erase(it);
    return Result<void>::ok();
}

Result<void> MacOSVirtualDisplay::destroy_all_displays() {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (state_->temporary_primary_id.has_value()) {
        (void)restore_primary_display_locked();
    }

    @autoreleasepool {
        for (auto &[_, rec] : state_->displays) {
            vmoni_release_retained_ptr(rec.virtual_display_obj);
        }
    }
    state_->displays.clear();
    return Result<void>::ok();
}

std::vector<DisplayInfo> MacOSVirtualDisplay::list_displays() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::vector<DisplayInfo> result;
    result.reserve(state_->displays.size());
    for (const auto &[_, rec] : state_->displays) {
        result.push_back(rec.info);
    }
    return result;
}

Result<void> MacOSVirtualDisplay::restore_primary_display_locked() {
    if (!state_->saved_primary_display.has_value()) {
        state_->temporary_primary_id.reset();
        return Result<void>::ok();
    }

    const CGDirectDisplayID orig_primary = *state_->saved_primary_display;
    const CGRect orig_bounds = CGDisplayBounds(orig_primary);
    const int32_t dx = static_cast<int32_t>(std::lround(orig_bounds.origin.x));
    const int32_t dy = static_cast<int32_t>(std::lround(orig_bounds.origin.y));

    uint32_t count = 0;
    CGGetActiveDisplayList(0, nullptr, &count);
    std::vector<CGDirectDisplayID> active(count);
    CGGetActiveDisplayList(count, active.data(), &count);

    CGDisplayConfigRef cfg = nullptr;
    if (CGBeginDisplayConfiguration(&cfg) != kCGErrorSuccess || cfg == nullptr) {
        state_->saved_primary_display.reset();
        state_->temporary_primary_id.reset();
        return Result<void>::err("CGBeginDisplayConfiguration failed while restoring primary display");
    }

    for (CGDirectDisplayID did : active) {
        const CGRect b = CGDisplayBounds(did);
        const int32_t nx = static_cast<int32_t>(std::lround(b.origin.x)) - dx;
        const int32_t ny = static_cast<int32_t>(std::lround(b.origin.y)) - dy;
        CGConfigureDisplayOrigin(cfg, did, nx, ny);
    }

    const CGError err = CGCompleteDisplayConfiguration(cfg, kCGConfigureForSession);
    state_->saved_primary_display.reset();
    state_->temporary_primary_id.reset();
    if (err != kCGErrorSuccess) {
        return Result<void>::err("CGCompleteDisplayConfiguration failed (err=" + std::to_string(err) + ")");
    }
    return Result<void>::ok();
}

Result<void> MacOSVirtualDisplay::set_temporary_primary(const DisplayId &id, bool enable) {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (!enable) {
        if (state_->temporary_primary_id.has_value() && *state_->temporary_primary_id == id) {
            return restore_primary_display_locked();
        }
        return Result<void>::ok();
    }

    auto it = state_->displays.find(id);
    if (it == state_->displays.end() || it->second.display_id == kCGNullDirectDisplay) {
        return Result<void>::err("Display not found: " + id);
    }

    if (!state_->saved_primary_display.has_value()) {
        state_->saved_primary_display = CGMainDisplayID();
    }

    const CGDirectDisplayID target_id = it->second.display_id;
    const CGRect target_bounds = CGDisplayBounds(target_id);
    const int32_t dx = static_cast<int32_t>(std::lround(target_bounds.origin.x));
    const int32_t dy = static_cast<int32_t>(std::lround(target_bounds.origin.y));

    uint32_t count = 0;
    CGGetActiveDisplayList(0, nullptr, &count);
    std::vector<CGDirectDisplayID> active(count);
    CGGetActiveDisplayList(count, active.data(), &count);

    CGDisplayConfigRef cfg = nullptr;
    if (CGBeginDisplayConfiguration(&cfg) != kCGErrorSuccess || cfg == nullptr) {
        return Result<void>::err("CGBeginDisplayConfiguration failed");
    }

    for (CGDirectDisplayID did : active) {
        const CGRect b = CGDisplayBounds(did);
        const int32_t nx = static_cast<int32_t>(std::lround(b.origin.x)) - dx;
        const int32_t ny = static_cast<int32_t>(std::lround(b.origin.y)) - dy;
        CGConfigureDisplayOrigin(cfg, did, nx, ny);
    }

    const CGError err = CGCompleteDisplayConfiguration(cfg, kCGConfigureForSession);
    if (err != kCGErrorSuccess) {
        return Result<void>::err("Failed to set temporary primary display (err=" + std::to_string(err) + ")");
    }

    state_->temporary_primary_id = id;
    return Result<void>::ok();
}

// ============================================================================
// MacOSFrameCapture (ScreenCaptureKit SCStream -> IOSurface -> MTLTexture)
// ============================================================================

MacOSFrameCapture::MacOSFrameCapture(std::shared_ptr<MacOSSharedState> state) : state_(std::move(state)) {}

MacOSFrameCapture::~MacOSFrameCapture() {
    std::vector<DisplayId> ids;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (const auto &[id, _] : sessions_) {
            ids.push_back(id);
        }
    }
    for (const auto &id : ids) {
        (void)stop(id);
    }
}

Result<void> MacOSFrameCapture::start(const DisplayId &display_id) {
    if (@available(macOS 12.3, *)) {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        if (sessions_.contains(display_id)) {
            return Result<void>::ok();
        }

        const auto cg_id_opt = state_->get_cg_display_id(display_id);
        if (!cg_id_opt.has_value()) {
            return Result<void>::err("Cannot start capture; unknown display: " + display_id);
        }
        const CGDirectDisplayID target_cg_id = *cg_id_opt;

        @autoreleasepool {
            id<MTLDevice> mtl_device = MTLCreateSystemDefaultDevice();
            if (mtl_device == nil) {
                return Result<void>::err("No Metal GPU device available for ScreenCaptureKit");
            }

            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            __block SCDisplay *matched_display = nil;
            __block std::string fetch_error;

            [SCShareableContent
                getShareableContentWithCompletionHandler:^(SCShareableContent *content, NSError *error) {
                  if (error != nil || content == nil) {
                      fetch_error = error != nil ? std::string([[error localizedDescription] UTF8String])
                                                 : "Empty SCShareableContent";
                  } else {
                      for (SCDisplay *d in content.displays) {
                          if (d.displayID == target_cg_id) {
#if __has_feature(objc_arc)
                              matched_display = d;
#else
                              matched_display = [d retain];
#endif
                              break;
                          }
                      }
                      if (matched_display == nil) {
                          fetch_error =
                              "Virtual display not found in SCShareableContent (check Screen Recording permission)";
                      }
                  }
                  dispatch_semaphore_signal(sem);
                }];

            const dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC);
            if (dispatch_semaphore_wait(sem, timeout) != 0) {
#if !__has_feature(objc_arc)
                dispatch_release(sem);
                [mtl_device release];
#endif
                return Result<void>::err("Timed out waiting for SCShareableContent");
            }
#if !__has_feature(objc_arc)
            dispatch_release(sem);
#endif

            if (matched_display == nil) {
                VMONI_OBJC_RELEASE(mtl_device);
                return Result<void>::err(fetch_error.empty() ? "Failed to locate SCDisplay" : fetch_error);
            }

            auto session = std::make_shared<MacOSCaptureSession>();
            session->display_id = display_id;
            session->cg_display_id = target_cg_id;
#if __has_feature(objc_arc)
            session->metal_device = (__bridge_retained void *)mtl_device;
#else
            session->metal_device = (void *)mtl_device; // MTLCreateSystemDefaultDevice returns +1
#endif
            session->capture_queue =
                dispatch_queue_create(("dev.vmoni.capture." + display_id).c_str(), DISPATCH_QUEUE_SERIAL);

            SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:matched_display excludingWindows:@[]];

            SCStreamConfiguration *stream_cfg = [[SCStreamConfiguration alloc] init];
            stream_cfg.width = matched_display.width;
            stream_cfg.height = matched_display.height;
            stream_cfg.pixelFormat = 'BGRA'; // kCVPixelFormatType_32BGRA
            stream_cfg.queueDepth = 2;
            stream_cfg.showsCursor = YES;
            VMONI_OBJC_RELEASE(matched_display);

            VMoniSCStreamDelegate *delegate = [[VMoniSCStreamDelegate alloc] initWithSession:session];
            SCStream *stream = [[SCStream alloc] initWithFilter:filter configuration:stream_cfg delegate:delegate];
            VMONI_OBJC_RELEASE(filter);
            VMONI_OBJC_RELEASE(stream_cfg);

            NSError *add_err = nil;
            const BOOL added = [stream addStreamOutput:delegate
                                                  type:SCStreamOutputTypeScreen
                                    sampleHandlerQueue:session->capture_queue
                                                 error:&add_err];
            if (!added) {
                std::string msg = add_err != nil ? std::string([[add_err localizedDescription] UTF8String])
                                                 : "Failed to add SCStreamOutput";
                VMONI_OBJC_RELEASE(stream);
                VMONI_OBJC_RELEASE(delegate);
                return Result<void>::err(msg);
            }

            dispatch_semaphore_t start_sem = dispatch_semaphore_create(0);
            __block std::string start_error;
            [stream startCaptureWithCompletionHandler:^(NSError *error) {
              if (error != nil) {
                  start_error = std::string([[error localizedDescription] UTF8String]);
              }
              dispatch_semaphore_signal(start_sem);
            }];

            const dispatch_time_t start_timeout = dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC);
            if (dispatch_semaphore_wait(start_sem, start_timeout) != 0) {
                start_error = "Timed out starting SCStream capture";
            }
#if !__has_feature(objc_arc)
            dispatch_release(start_sem);
#endif

            if (!start_error.empty()) {
                VMONI_OBJC_RELEASE(stream);
                VMONI_OBJC_RELEASE(delegate);
                return Result<void>::err(start_error);
            }

#if __has_feature(objc_arc)
            session->stream_obj = (__bridge_retained void *)stream;
            session->delegate_obj = (__bridge_retained void *)delegate;
#else
            session->stream_obj = (void *)stream;
            session->delegate_obj = (void *)delegate;
#endif
            sessions_.emplace(display_id, std::move(session));
            return Result<void>::ok();
        }
    } else {
        return Result<void>::err("ScreenCaptureKit requires macOS 12.3 or later");
    }
}

Result<void> MacOSFrameCapture::stop(const DisplayId &id) {
    std::shared_ptr<MacOSCaptureSession> session;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) {
            return Result<void>::ok();
        }
        session = std::move(it->second);
        sessions_.erase(it);
    }

    if (@available(macOS 12.3, *)) {
        @autoreleasepool {
            if (session->stream_obj != nullptr) {
                SCStream *stream = VMONI_OBJC_BRIDGE(SCStream *, session->stream_obj);
                dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                [stream stopCaptureWithCompletionHandler:^(NSError * /*error*/) {
                  dispatch_semaphore_signal(sem);
                }];
                (void)dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));
#if !__has_feature(objc_arc)
                dispatch_release(sem);
#endif
            }
        }
    }

    return Result<void>::ok();
}

std::optional<CapturedFrame> MacOSFrameCapture::acquire_latest_frame(const DisplayId &id) {
    std::shared_ptr<MacOSCaptureSession> session;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) {
            return std::nullopt;
        }
        session = it->second;
    }

    std::lock_guard<std::mutex> lock(session->mailbox_mutex);
    if (!session->has_frame) {
        return std::nullopt;
    }
    return session->latest_frame;
}

// ============================================================================
// MacOSInputInjector (CGEventCreateMouseEvent / CGEventCreateKeyboardEvent)
// ============================================================================

MacOSInputInjector::MacOSInputInjector(std::shared_ptr<MacOSSharedState> state) : state_(std::move(state)) {}

Result<void> MacOSInputInjector::send_input(const DisplayId &id, const InputEvent &event) {
    const auto bounds_opt = state_->get_display_bounds(id);
    if (!bounds_opt.has_value()) {
        return Result<void>::err("Cannot inject input; display not found: " + id);
    }
    const CGRect bounds = *bounds_opt;

    if (const auto *move = std::get_if<MouseMoveEvent>(&event)) {
        CGPoint pt{};
        {
            std::lock_guard<std::mutex> lock(cursor_mutex_);
            if (move->relative_mode) {
                if (!has_last_point_) {
                    last_point_ = CGPointMake(bounds.origin.x + bounds.size.width * 0.5,
                                              bounds.origin.y + bounds.size.height * 0.5);
                    has_last_point_ = true;
                }
                last_point_.x = std::clamp(last_point_.x + static_cast<double>(move->rel_dx), bounds.origin.x,
                                           bounds.origin.x + bounds.size.width);
                last_point_.y = std::clamp(last_point_.y + static_cast<double>(move->rel_dy), bounds.origin.y,
                                           bounds.origin.y + bounds.size.height);
                pt = last_point_;
            } else {
                const double nx = std::clamp(static_cast<double>(move->norm_x), 0.0, 1.0);
                const double ny = std::clamp(static_cast<double>(move->norm_y), 0.0, 1.0);
                pt = CGPointMake(bounds.origin.x + nx * bounds.size.width, bounds.origin.y + ny * bounds.size.height);
                last_point_ = pt;
                has_last_point_ = true;
            }
        }

        CGEventRef ev = CGEventCreateMouseEvent(nullptr, kCGEventMouseMoved, pt, kCGMouseButtonLeft);
        if (ev == nullptr) {
            return Result<void>::err("CGEventCreateMouseEvent failed");
        }
        if (move->relative_mode) {
            CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, static_cast<int64_t>(std::llround(move->rel_dx)));
            CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, static_cast<int64_t>(std::llround(move->rel_dy)));
        }
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        return Result<void>::ok();
    }

    if (const auto *btn = std::get_if<MouseButtonEvent>(&event)) {
        const double nx = std::clamp(static_cast<double>(btn->norm_x), 0.0, 1.0);
        const double ny = std::clamp(static_cast<double>(btn->norm_y), 0.0, 1.0);
        const CGPoint pt =
            CGPointMake(bounds.origin.x + nx * bounds.size.width, bounds.origin.y + ny * bounds.size.height);

        CGEventType ev_type = kCGEventNull;
        CGMouseButton cg_btn = kCGMouseButtonLeft;
        switch (btn->button) {
        case 1:
            ev_type = btn->pressed ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
            cg_btn = kCGMouseButtonLeft;
            break;
        case 2:
            ev_type = btn->pressed ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
            cg_btn = kCGMouseButtonCenter;
            break;
        case 3:
            ev_type = btn->pressed ? kCGEventRightMouseDown : kCGEventRightMouseUp;
            cg_btn = kCGMouseButtonRight;
            break;
        default:
            return Result<void>::err("Unsupported mouse button: " + std::to_string(btn->button));
        }

        CGEventRef ev = CGEventCreateMouseEvent(nullptr, ev_type, pt, cg_btn);
        if (ev == nullptr) {
            return Result<void>::err("CGEventCreateMouseEvent (button) failed");
        }
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        return Result<void>::ok();
    }

    if (const auto *wheel = std::get_if<MouseWheelEvent>(&event)) {
        const int32_t dy = static_cast<int32_t>(std::lround(wheel->dy * 10.0f));
        const int32_t dx = static_cast<int32_t>(std::lround(wheel->dx * 10.0f));
        CGEventRef ev = CGEventCreateScrollWheelEvent(nullptr, kCGScrollEventUnitPixel, 2, dy, dx);
        if (ev == nullptr) {
            return Result<void>::err("CGEventCreateScrollWheelEvent failed");
        }
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        return Result<void>::ok();
    }

    if (const auto *key = std::get_if<KeyEvent>(&event)) {
        CGEventRef ev =
            CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(key->scancode & 0xFFFF), key->pressed);
        if (ev == nullptr) {
            return Result<void>::err("CGEventCreateKeyboardEvent failed");
        }
        if (key->modifiers != 0) {
            CGEventFlags flags = 0;
            if ((key->modifiers & 0x01) != 0)
                flags |= kCGEventFlagMaskShift;
            if ((key->modifiers & 0x02) != 0)
                flags |= kCGEventFlagMaskControl;
            if ((key->modifiers & 0x04) != 0)
                flags |= kCGEventFlagMaskAlternate;
            if ((key->modifiers & 0x08) != 0)
                flags |= kCGEventFlagMaskCommand;
            CGEventSetFlags(ev, flags);
        }
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
        return Result<void>::ok();
    }

    return Result<void>::err("Unknown input event type");
}

// ============================================================================
// MacOSAppLauncher (NSWorkspace / NSTask + AXUIElement window placement)
// ============================================================================

MacOSAppLauncher::MacOSAppLauncher(std::shared_ptr<MacOSSharedState> state, IVirtualDisplay *display_backend)
    : state_(std::move(state)), display_backend_(display_backend) {}

void MacOSAppLauncher::place_app_windows_on_display(pid_t pid, CGRect target_bounds) {
    if (!AXIsProcessTrusted() || pid <= 0) {
        return;
    }

    AXUIElementRef app_elem = AXUIElementCreateApplication(pid);
    if (app_elem == nullptr) {
        return;
    }

    bool moved_any = false;
    for (int attempt = 0; attempt < 30 && !moved_any; ++attempt) {
        CFTypeRef windows_ref = nullptr;
        const AXError err = AXUIElementCopyAttributeValue(app_elem, kAXWindowsAttribute, &windows_ref);
        if (err == kAXErrorSuccess && windows_ref != nullptr) {
            CFArrayRef windows = static_cast<CFArrayRef>(windows_ref);
            const CFIndex count = CFArrayGetCount(windows);
            for (CFIndex i = 0; i < count; ++i) {
                AXUIElementRef win = static_cast<AXUIElementRef>(CFArrayGetValueAtIndex(windows, i));
                if (win == nullptr) {
                    continue;
                }
                CGPoint new_pos = CGPointMake(target_bounds.origin.x + 32.0, target_bounds.origin.y + 32.0);
                AXValueRef pos_val = AXValueCreate(static_cast<AXValueType>(kAXValueCGPointType), &new_pos);
                if (pos_val != nullptr) {
                    if (AXUIElementSetAttributeValue(win, kAXPositionAttribute, pos_val) == kAXErrorSuccess) {
                        moved_any = true;
                    }
                    CFRelease(pos_val);
                }
            }
            CFRelease(windows_ref);
        }

        if (!moved_any) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    CFRelease(app_elem);
}

Result<LaunchedProcess> MacOSAppLauncher::launch(const LaunchRequest &request) {
    if (request.executable.empty()) {
        return Result<LaunchedProcess>::err("Executable path cannot be empty");
    }

    const auto bounds_opt = state_->get_display_bounds(request.target_display);
    if (!bounds_opt.has_value()) {
        return Result<LaunchedProcess>::err("Target display not found: " + request.target_display);
    }

    if (request.set_temporary_primary && display_backend_ != nullptr) {
        auto prim_res = display_backend_->set_temporary_primary(request.target_display, true);
        if (prim_res.is_err()) {
            return Result<LaunchedProcess>::err("Failed to set temporary primary before launch: " + prim_res.error());
        }
    }

    @autoreleasepool {
        NSString *exec_path = [NSString stringWithUTF8String:request.executable.c_str()];
        NSMutableArray<NSString *> *ns_args = [NSMutableArray arrayWithCapacity:request.args.size()];
        for (const auto &a : request.args) {
            [ns_args addObject:[NSString stringWithUTF8String:a.c_str()]];
        }

        pid_t launched_pid = 0;
        const bool is_app_bundle = [exec_path hasSuffix:@".app"];

        if (is_app_bundle) {
            NSURL *app_url = [NSURL fileURLWithPath:exec_path];
            NSWorkspaceOpenConfiguration *open_cfg = [NSWorkspaceOpenConfiguration configuration];
            open_cfg.arguments = ns_args;
            open_cfg.activates = YES;

            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            __block pid_t block_pid = 0;
            __block std::string launch_err;

            [[NSWorkspace sharedWorkspace]
                openApplicationAtURL:app_url
                       configuration:open_cfg
                   completionHandler:^(NSRunningApplication *app, NSError *error) {
                     if (error != nil || app == nil) {
                         launch_err = error != nil ? std::string([[error localizedDescription] UTF8String])
                                                   : "NSWorkspace failed to launch application";
                     } else {
                         block_pid = app.processIdentifier;
                     }
                     dispatch_semaphore_signal(sem);
                   }];

            const dispatch_time_t timeout = dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC);
            if (dispatch_semaphore_wait(sem, timeout) != 0) {
                launch_err = "Timed out launching .app bundle";
            }
#if !__has_feature(objc_arc)
            dispatch_release(sem);
#endif

            if (!launch_err.empty()) {
                if (request.set_temporary_primary && display_backend_ != nullptr) {
                    (void)display_backend_->set_temporary_primary(request.target_display, false);
                }
                return Result<LaunchedProcess>::err(launch_err);
            }
            launched_pid = block_pid;
        } else {
            NSTask *task = [[NSTask alloc] init];
            task.executableURL = [NSURL fileURLWithPath:exec_path];
            task.arguments = ns_args;
            if (!request.working_dir.empty()) {
                NSString *wd = [NSString stringWithUTF8String:request.working_dir.c_str()];
                task.currentDirectoryURL = [NSURL fileURLWithPath:wd];
            }

            NSError *err = nil;
            const BOOL ok = [task launchAndReturnError:&err];
            if (!ok) {
                std::string msg =
                    err != nil ? std::string([[err localizedDescription] UTF8String]) : "NSTask launch failed";
                VMONI_OBJC_RELEASE(task);
                if (request.set_temporary_primary && display_backend_ != nullptr) {
                    (void)display_backend_->set_temporary_primary(request.target_display, false);
                }
                return Result<LaunchedProcess>::err(msg);
            }
            launched_pid = task.processIdentifier;
            VMONI_OBJC_RELEASE(task);
        }

        if (request.set_temporary_primary) {
            std::lock_guard<std::mutex> lock(proc_mutex_);
            temp_primary_by_pid_[static_cast<uint64_t>(launched_pid)] = request.target_display;
        }

        const CGRect target_bounds = *bounds_opt;
        std::thread([launched_pid, target_bounds]() {
            MacOSAppLauncher::place_app_windows_on_display(launched_pid, target_bounds);
        }).detach();

        return Result<LaunchedProcess>::ok(LaunchedProcess{
            .pid = static_cast<uint64_t>(launched_pid),
            .target_display = request.target_display,
            .executable = request.executable,
            .running = true,
        });
    }
}

bool MacOSAppLauncher::is_running(uint64_t pid) const {
    if (pid == 0) {
        return false;
    }
    return kill(static_cast<pid_t>(pid), 0) == 0;
}

Result<void> MacOSAppLauncher::terminate(uint64_t pid) {
    if (pid == 0) {
        return Result<void>::err("Invalid PID 0");
    }

    const pid_t target_pid = static_cast<pid_t>(pid);
    bool terminated = false;

    @autoreleasepool {
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:target_pid];
        if (app != nil) {
            terminated = [app terminate] == YES;
        }
    }

    if (!terminated) {
        if (kill(target_pid, SIGTERM) == 0) {
            terminated = true;
        }
    }

    std::optional<DisplayId> revert_display;
    {
        std::lock_guard<std::mutex> lock(proc_mutex_);
        auto it = temp_primary_by_pid_.find(pid);
        if (it != temp_primary_by_pid_.end()) {
            revert_display = it->second;
            temp_primary_by_pid_.erase(it);
        }
    }
    if (revert_display.has_value() && display_backend_ != nullptr) {
        (void)display_backend_->set_temporary_primary(*revert_display, false);
    }

    if (!terminated) {
        return Result<void>::err("Failed to terminate process PID " + std::to_string(pid));
    }
    return Result<void>::ok();
}

std::filesystem::path MacOSStartupManager::startup_entry_path() const {
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / "Library" / "LaunchAgents" / "com.vmoni.app.plist";
    }
    return {};
}

bool MacOSStartupManager::is_supported() const { return !startup_entry_path().empty(); }

bool MacOSStartupManager::is_enabled() const {
    const auto path = startup_entry_path();
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(path, ec) && !ec;
}

Result<void> MacOSStartupManager::set_enabled(bool enable, const std::string &executable_path,
                                              const std::vector<std::string> &args) {
    const auto path = startup_entry_path();
    if (path.empty()) {
        return Result<void>::err("Cannot determine macOS LaunchAgents directory (HOME unset)");
    }

    if (!enable) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            std::filesystem::remove(path, ec);
            if (ec) {
                return Result<void>::err("Failed to remove LaunchAgent plist: " + ec.message());
            }
        }
        return Result<void>::ok();
    }

    std::string resolved_exe = executable_path;
    if (resolved_exe.empty()) {
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        if (size > 0) {
            std::string buf(size, '\0');
            if (_NSGetExecutablePath(buf.data(), &size) == 0) {
                resolved_exe = std::filesystem::weakly_canonical(buf.c_str()).string();
            }
        }
    }
    if (resolved_exe.empty()) {
        return Result<void>::err("Cannot resolve v-moni executable path for LaunchAgent");
    }

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return Result<void>::err("Failed to create LaunchAgents directory: " + ec.message());
    }

    std::ofstream ofs(path, std::ios::out | std::ios::trunc);
    if (!ofs.is_open()) {
        return Result<void>::err("Failed to write LaunchAgent plist: " + path.string());
    }

    ofs << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        << "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        << "<plist version=\"1.0\">\n"
        << "<dict>\n"
        << "  <key>Label</key>\n"
        << "  <string>com.vmoni.app</string>\n"
        << "  <key>ProgramArguments</key>\n"
        << "  <array>\n"
        << "    <string>" << resolved_exe << "</string>\n";
    for (const auto &arg : args) {
        ofs << "    <string>" << arg << "</string>\n";
    }
    ofs << "  </array>\n"
        << "  <key>RunAtLoad</key>\n"
        << "  <true/>\n"
        << "</dict>\n"
        << "</plist>\n";

    if (!ofs.good()) {
        return Result<void>::err("Failed while writing LaunchAgent plist: " + path.string());
    }
    return Result<void>::ok();
}

} // namespace vmoni::macos

namespace vmoni {

PlatformBackend create_platform_backend() {
    auto shared = std::make_shared<macos::MacOSSharedState>();
    auto display = std::make_unique<macos::MacOSVirtualDisplay>(shared);
    auto *display_raw = display.get();
    auto capture = std::make_unique<macos::MacOSFrameCapture>(shared);
    auto input = std::make_unique<macos::MacOSInputInjector>(shared);
    auto launcher = std::make_unique<macos::MacOSAppLauncher>(shared, display_raw);
    auto startup = std::make_unique<macos::MacOSStartupManager>();

    return PlatformBackend{
        .display = std::move(display),
        .capture = std::move(capture),
        .input = std::move(input),
        .launcher = std::move(launcher),
        .startup = std::move(startup),
    };
}

} // namespace vmoni

#endif // __APPLE__
