// OpenXR + EGL plumbing: instance, session, stereo swapchains, controller input.
#pragma once
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <jni.h>
#ifndef XR_USE_PLATFORM_ANDROID
#define XR_USE_PLATFORM_ANDROID
#endif
#ifndef XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_GRAPHICS_API_OPENGL_ES
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include "gfx.h"
#include <functional>
#include <vector>

struct android_app;

struct HandInput {
    bool aimValid = false;
    Pose aim;               // stage space; -Z points forward
    float trigger = 0, grip = 0;
    bool primary = false;   // A / X
    bool secondary = false; // B / Y
    bool stickClick = false;
    bool menu = false;      // left controller menu button
    Vec2 stick;
};

class XrApp {
public:
    bool init(android_app* app);
    void shutdown();

    // Returns false when the app should exit.
    bool pollEvents();
    bool sessionRunning() const { return running_; }
    bool focused() const { return state_ == XR_SESSION_STATE_FOCUSED; }
    bool consumeSpaceChanged() { bool c = spaceChanged_; spaceChanged_ = false; return c; }

    // One frame. render(eye, proj, view) is called per eye with the eye's FBO bound.
    void frame(const std::function<void(XrTime)>& update,
               const std::function<void(int eye, const Mat4& proj, const Mat4& view, const Vec3& eyePos)>& render);

    HandInput hands[2];  // 0 = left, 1 = right
    double displayHz = 72.0;  // from the runtime's predicted display period
    Pose head;
    bool headValid = false;

    void haptic(int hand, float amplitude, float seconds);
    EGLDisplay eglDisplay() const { return display_; }
    EGLConfig eglConfig() const { return config_; }
    EGLContext eglContext() const { return context_; }
    std::vector<float> refreshRates() const { return rates_; }
    void requestRefreshRate(float hz);

private:
    bool createSwapchains();
    void createActions();
    void syncInput(XrTime t);

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId system_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace stage_ = XR_NULL_HANDLE, viewSpace_ = XR_NULL_HANDLE;
    XrSessionState state_ = XR_SESSION_STATE_UNKNOWN;
    bool running_ = false, spaceChanged_ = false;

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLConfig config_ = nullptr;

    struct Eye {
        XrSwapchain swapchain = XR_NULL_HANDLE;
        int w = 0, h = 0;
        std::vector<GLuint> fbos, depths;
    } eyes_[2];
    std::vector<XrViewConfigurationView> viewConfigs_;
    bool msaa_ = false;

    XrActionSet actionSet_ = XR_NULL_HANDLE;
    XrAction aAim_, aTrigger_, aGrip_, aPrimary_, aSecondary_, aStick_, aStickClick_, aMenu_, aHaptic_;
    XrPath handPath_[2] = {};
    XrSpace aimSpace_[2] = {};

    bool hasRefreshExt_ = false;
    bool hasPerfExt_ = false;
    std::vector<float> rates_;
    PFN_xrEnumerateDisplayRefreshRatesFB pEnumRates_ = nullptr;
    PFN_xrRequestDisplayRefreshRateFB pRequestRate_ = nullptr;
};
