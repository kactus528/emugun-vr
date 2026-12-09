#include "xr_app.h"
#include "log.h"
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <android_native_app_glue.h>
#include <cstring>

#define XR_CHECK(call)                                                        \
    do {                                                                      \
        XrResult r_ = (call);                                                 \
        if (XR_FAILED(r_)) { LOGE("%s failed: %d", #call, (int)r_); return false; } \
    } while (0)

static PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC pFbTexMS = nullptr;
static PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC pRbStorageMS = nullptr;
static constexpr int kMsaa = 4;

static Pose toPose(const XrPosef& p) {
    Pose o;
    o.q = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
    o.p = {p.position.x, p.position.y, p.position.z};
    return o;
}

bool XrApp::init(android_app* app) {
    // Loader
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    if (XR_SUCCEEDED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                           (PFN_xrVoidFunction*)&initLoader)) && initLoader) {
        XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        li.applicationVM = app->activity->vm;
        li.applicationContext = app->activity->clazz;
        initLoader((XrLoaderInitInfoBaseHeaderKHR*)&li);
    }

    // Extensions
    uint32_t extCount = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr);
    std::vector<XrExtensionProperties> exts(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data());
    std::vector<const char*> enable = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
                                       XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
    for (auto& e : exts)
        if (!std::strcmp(e.extensionName, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)) {
            hasRefreshExt_ = true;
            enable.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
        } else if (!std::strcmp(e.extensionName, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)) {
            hasPerfExt_ = true;
            enable.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
        }

    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    android.applicationVM = app->activity->vm;
    android.applicationActivity = app->activity->clazz;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &android;
    std::strncpy(ci.applicationInfo.applicationName, "EmuGun VR", XR_MAX_APPLICATION_NAME_SIZE - 1);
    ci.applicationInfo.applicationVersion = 1;
    std::strncpy(ci.applicationInfo.engineName, "emugun", XR_MAX_ENGINE_NAME_SIZE - 1);
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    ci.enabledExtensionCount = (uint32_t)enable.size();
    ci.enabledExtensionNames = enable.data();
    XR_CHECK(xrCreateInstance(&ci, &instance_));

    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(instance_, &sgi, &system_));

    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReqs = nullptr;
    XR_CHECK(xrGetInstanceProcAddr(instance_, "xrGetOpenGLESGraphicsRequirementsKHR",
                                   (PFN_xrVoidFunction*)&getReqs));
    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    XR_CHECK(getReqs(instance_, system_, &reqs));

    // EGL
    display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display_, nullptr, nullptr);
    const EGLint cfgAttr[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_SAMPLES, 0,
                              EGL_RENDERABLE_TYPE, 0x40 /* EGL_OPENGL_ES3_BIT_KHR */,
                              EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(display_, cfgAttr, &config_, 1, &n) || n < 1) {
        LOGE("eglChooseConfig failed");
        return false;
    }
    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, ctxAttr);
    const EGLint pbAttr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    surface_ = eglCreatePbufferSurface(display_, config_, pbAttr);
    if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
        LOGE("eglMakeCurrent failed");
        return false;
    }
    const char* glExt = (const char*)glGetString(GL_EXTENSIONS);
    if (glExt && std::strstr(glExt, "GL_EXT_multisampled_render_to_texture")) {
        pFbTexMS = (PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
        pRbStorageMS = (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        msaa_ = pFbTexMS && pRbStorageMS;
    }
    LOGI("GL: %s, MSAA %s", glGetString(GL_RENDERER), msaa_ ? "on" : "off");

    // Session
    XrGraphicsBindingOpenGLESAndroidKHR gb{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    gb.display = display_;
    gb.config = config_;
    gb.context = context_;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &gb;
    sci.systemId = system_;
    XR_CHECK(xrCreateSession(instance_, &sci, &session_));

    // Spaces: stage (floor-level, room-scale) if available.
    uint32_t spaceCount = 0;
    xrEnumerateReferenceSpaces(session_, 0, &spaceCount, nullptr);
    std::vector<XrReferenceSpaceType> spaces(spaceCount);
    xrEnumerateReferenceSpaces(session_, spaceCount, &spaceCount, spaces.data());
    bool hasStage = false;
    for (auto s : spaces) hasStage |= s == XR_REFERENCE_SPACE_TYPE_STAGE;
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace.orientation.w = 1;
    if (hasStage) {
        rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    } else {
        rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        rs.poseInReferenceSpace.position.y = -1.6f;
    }
    XR_CHECK(xrCreateReferenceSpace(session_, &rs, &stage_));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    rs.poseInReferenceSpace.position.y = 0;
    XR_CHECK(xrCreateReferenceSpace(session_, &rs, &viewSpace_));

    if (!createSwapchains()) return false;
    createActions();

    if (hasRefreshExt_) {
        xrGetInstanceProcAddr(instance_, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&pEnumRates_);
        xrGetInstanceProcAddr(instance_, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&pRequestRate_);
        if (pEnumRates_) {
            uint32_t rc = 0;
            pEnumRates_(session_, 0, &rc, nullptr);
            rates_.resize(rc);
            pEnumRates_(session_, rc, &rc, rates_.data());
        }
    }
    return true;
}

bool XrApp::createSwapchains() {
    uint32_t vc = 0;
    xrEnumerateViewConfigurationViews(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &vc, nullptr);
    viewConfigs_.assign(vc, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    xrEnumerateViewConfigurationViews(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, vc, &vc,
                                      viewConfigs_.data());
    if (vc < 2) return false;

    uint32_t fc = 0;
    xrEnumerateSwapchainFormats(session_, 0, &fc, nullptr);
    std::vector<int64_t> formats(fc);
    xrEnumerateSwapchainFormats(session_, fc, &fc, formats.data());
    int64_t format = GL_RGBA8;
    for (auto f : formats)
        if (f == GL_SRGB8_ALPHA8) format = f;

    for (int e = 0; e < 2; ++e) {
        Eye& eye = eyes_[e];
        eye.w = (int)viewConfigs_[e].recommendedImageRectWidth;
        eye.h = (int)viewConfigs_[e].recommendedImageRectHeight;
        XrSwapchainCreateInfo sc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sc.format = format;
        sc.sampleCount = 1;
        sc.width = eye.w;
        sc.height = eye.h;
        sc.faceCount = 1;
        sc.arraySize = 1;
        sc.mipCount = 1;
        XR_CHECK(xrCreateSwapchain(session_, &sc, &eye.swapchain));
        uint32_t ic = 0;
        xrEnumerateSwapchainImages(eye.swapchain, 0, &ic, nullptr);
        std::vector<XrSwapchainImageOpenGLESKHR> imgs(ic, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        xrEnumerateSwapchainImages(eye.swapchain, ic, &ic, (XrSwapchainImageBaseHeader*)imgs.data());
        eye.fbos.resize(ic);
        eye.depths.resize(ic);
        glGenFramebuffers(ic, eye.fbos.data());
        glGenRenderbuffers(ic, eye.depths.data());
        for (uint32_t i = 0; i < ic; ++i) {
            glBindRenderbuffer(GL_RENDERBUFFER, eye.depths[i]);
            if (msaa_) pRbStorageMS(GL_RENDERBUFFER, kMsaa, GL_DEPTH_COMPONENT24, eye.w, eye.h);
            else glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, eye.w, eye.h);
            glBindFramebuffer(GL_FRAMEBUFFER, eye.fbos[i]);
            if (msaa_) pFbTexMS(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, imgs[i].image, 0, kMsaa);
            else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, imgs[i].image, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, eye.depths[i]);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) LOGE("FBO incomplete");
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    return true;
}

static XrPath path(XrInstance inst, const char* s) {
    XrPath p = XR_NULL_PATH;
    xrStringToPath(inst, s, &p);
    return p;
}

void XrApp::createActions() {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(asci.actionSetName, "gameplay");
    std::strcpy(asci.localizedActionSetName, "Gameplay");
    xrCreateActionSet(instance_, &asci, &actionSet_);
    handPath_[0] = path(instance_, "/user/hand/left");
    handPath_[1] = path(instance_, "/user/hand/right");

    auto make = [&](XrAction& a, const char* name, XrActionType type) {
        XrActionCreateInfo ac{XR_TYPE_ACTION_CREATE_INFO};
        ac.actionType = type;
        std::strcpy(ac.actionName, name);
        std::strcpy(ac.localizedActionName, name);
        ac.countSubactionPaths = 2;
        ac.subactionPaths = handPath_;
        xrCreateAction(actionSet_, &ac, &a);
    };
    make(aAim_, "aim", XR_ACTION_TYPE_POSE_INPUT);
    make(aTrigger_, "trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    make(aGrip_, "grip", XR_ACTION_TYPE_FLOAT_INPUT);
    make(aPrimary_, "primary", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(aSecondary_, "secondary", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(aStick_, "stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    make(aStickClick_, "stick_click", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(aMenu_, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    make(aHaptic_, "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);

    std::vector<XrActionSuggestedBinding> b = {
        {aAim_, path(instance_, "/user/hand/left/input/aim/pose")},
        {aAim_, path(instance_, "/user/hand/right/input/aim/pose")},
        {aTrigger_, path(instance_, "/user/hand/left/input/trigger/value")},
        {aTrigger_, path(instance_, "/user/hand/right/input/trigger/value")},
        {aGrip_, path(instance_, "/user/hand/left/input/squeeze/value")},
        {aGrip_, path(instance_, "/user/hand/right/input/squeeze/value")},
        {aPrimary_, path(instance_, "/user/hand/left/input/x/click")},
        {aPrimary_, path(instance_, "/user/hand/right/input/a/click")},
        {aSecondary_, path(instance_, "/user/hand/left/input/y/click")},
        {aSecondary_, path(instance_, "/user/hand/right/input/b/click")},
        {aStick_, path(instance_, "/user/hand/left/input/thumbstick")},
        {aStick_, path(instance_, "/user/hand/right/input/thumbstick")},
        {aStickClick_, path(instance_, "/user/hand/left/input/thumbstick/click")},
        {aStickClick_, path(instance_, "/user/hand/right/input/thumbstick/click")},
        {aMenu_, path(instance_, "/user/hand/left/input/menu/click")},
        {aHaptic_, path(instance_, "/user/hand/left/output/haptic")},
        {aHaptic_, path(instance_, "/user/hand/right/output/haptic")},
    };
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path(instance_, "/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = (uint32_t)b.size();
    sb.suggestedBindings = b.data();
    if (XR_FAILED(xrSuggestInteractionProfileBindings(instance_, &sb))) LOGE("binding suggestion failed");

    for (int h = 0; h < 2; ++h) {
        XrActionSpaceCreateInfo s{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        s.action = aAim_;
        s.subactionPath = handPath_[h];
        s.poseInActionSpace.orientation.w = 1;
        xrCreateActionSpace(session_, &s, &aimSpace_[h]);
    }
    XrSessionActionSetsAttachInfo at{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    at.countActionSets = 1;
    at.actionSets = &actionSet_;
    xrAttachSessionActionSets(session_, &at);
}

void XrApp::syncInput(XrTime t) {
    XrActiveActionSet active{actionSet_, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session_, &si))) return;

    for (int h = 0; h < 2; ++h) {
        HandInput& hi = hands[h];
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.subactionPath = handPath_[h];
        XrActionStateFloat f{XR_TYPE_ACTION_STATE_FLOAT};
        XrActionStateBoolean b{XR_TYPE_ACTION_STATE_BOOLEAN};
        XrActionStateVector2f v{XR_TYPE_ACTION_STATE_VECTOR2F};
        gi.action = aTrigger_; xrGetActionStateFloat(session_, &gi, &f); hi.trigger = f.isActive ? f.currentState : 0;
        gi.action = aGrip_; xrGetActionStateFloat(session_, &gi, &f); hi.grip = f.isActive ? f.currentState : 0;
        gi.action = aPrimary_; xrGetActionStateBoolean(session_, &gi, &b); hi.primary = b.isActive && b.currentState;
        gi.action = aSecondary_; xrGetActionStateBoolean(session_, &gi, &b); hi.secondary = b.isActive && b.currentState;
        gi.action = aStickClick_; xrGetActionStateBoolean(session_, &gi, &b); hi.stickClick = b.isActive && b.currentState;
        gi.action = aMenu_; xrGetActionStateBoolean(session_, &gi, &b); hi.menu = b.isActive && b.currentState;
        gi.action = aStick_; xrGetActionStateVector2f(session_, &gi, &v);
        hi.stick = v.isActive ? Vec2{v.currentState.x, v.currentState.y} : Vec2{};

        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        hi.aimValid = false;
        if (XR_SUCCEEDED(xrLocateSpace(aimSpace_[h], stage_, t, &loc))) {
            const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if ((loc.locationFlags & need) == need) {
                hi.aimValid = true;
                hi.aim = toPose(loc.pose);
            }
        }
    }
    XrSpaceLocation hl{XR_TYPE_SPACE_LOCATION};
    headValid = false;
    if (XR_SUCCEEDED(xrLocateSpace(viewSpace_, stage_, t, &hl)) &&
        (hl.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
        headValid = true;
        head = toPose(hl.pose);
    }
}

void XrApp::haptic(int hand, float amplitude, float seconds) {
    if (!running_) return;
    XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
    vib.amplitude = amplitude;
    vib.duration = (XrDuration)(seconds * 1e9);
    vib.frequency = XR_FREQUENCY_UNSPECIFIED;
    XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
    hi.action = aHaptic_;
    hi.subactionPath = handPath_[hand];
    xrApplyHapticFeedback(session_, &hi, (XrHapticBaseHeader*)&vib);
}

void XrApp::requestRefreshRate(float hz) {
    if (!pRequestRate_ || !running_) return;
    for (float r : rates_)
        if (std::fabs(r - hz) < 0.5f) {
            pRequestRate_(session_, r);
            return;
        }
}

bool XrApp::pollEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance_, &ev) == XR_SUCCESS) {
        switch (ev.type) {
        case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
            return false;
        case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
            spaceChanged_ = true;
            break;
        case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
            auto* sc = (XrEventDataSessionStateChanged*)&ev;
            state_ = sc->state;
            LOGI("session state %d", (int)state_);
            if (state_ == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (XR_SUCCEEDED(xrBeginSession(session_, &bi))) {
                    running_ = true;
                    // Emulators are CPU-heavy (the Saturn especially): ask for the high sustained clocks.
                    PFN_xrPerfSettingsSetPerformanceLevelEXT setPerf = nullptr;
                    if (hasPerfExt_ &&
                        XR_SUCCEEDED(xrGetInstanceProcAddr(instance_, "xrPerfSettingsSetPerformanceLevelEXT",
                                                           (PFN_xrVoidFunction*)&setPerf)) && setPerf) {
                        setPerf(session_, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
                        setPerf(session_, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
                    }
                }
            } else if (state_ == XR_SESSION_STATE_STOPPING) {
                xrEndSession(session_);
                running_ = false;
            } else if (state_ == XR_SESSION_STATE_EXITING || state_ == XR_SESSION_STATE_LOSS_PENDING) {
                return false;
            }
            break;
        }
        default:
            break;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return true;
}

void XrApp::frame(const std::function<void(XrTime)>& update,
                  const std::function<void(int, const Mat4&, const Mat4&, const Vec3&)>& render) {
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    if (XR_FAILED(xrWaitFrame(session_, &wi, &fs))) return;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(session_, &bi))) return;

    if (fs.predictedDisplayPeriod > 0) displayHz = 1e9 / (double)fs.predictedDisplayPeriod;
    syncInput(fs.predictedDisplayTime);
    update(fs.predictedDisplayTime);

    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    bool rendered = false;
    if (fs.shouldRender) {
        XrViewState vs{XR_TYPE_VIEW_STATE};
        XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = fs.predictedDisplayTime;
        li.space = stage_;
        uint32_t vc = 0;
        if (XR_SUCCEEDED(xrLocateViews(session_, &li, &vs, 2, &vc, views)) && vc == 2 &&
            (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
            for (int e = 0; e < 2; ++e) {
                Eye& eye = eyes_[e];
                uint32_t idx = 0;
                XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                xrAcquireSwapchainImage(eye.swapchain, &ai, &idx);
                XrSwapchainImageWaitInfo swi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                swi.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(eye.swapchain, &swi);

                glBindFramebuffer(GL_FRAMEBUFFER, eye.fbos[idx]);
                glViewport(0, 0, eye.w, eye.h);
                const XrFovf& fov = views[e].fov;
                Mat4 proj = Mat4::projection(fov.angleLeft, fov.angleRight, fov.angleUp, fov.angleDown, 0.03f, 60.0f);
                Pose eyePose = toPose(views[e].pose);
                Mat4 view = Mat4::fromPose(eyePose.inverse());
                render(e, proj, view, eyePose.p);
                const GLenum discard = GL_DEPTH_ATTACHMENT;
                glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &discard);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);

                XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(eye.swapchain, &ri);

                pv[e].pose = views[e].pose;
                pv[e].fov = views[e].fov;
                pv[e].subImage.swapchain = eye.swapchain;
                pv[e].subImage.imageRect.offset = {0, 0};
                pv[e].subImage.imageRect.extent = {eye.w, eye.h};
                pv[e].subImage.imageArrayIndex = 0;
            }
            layer.space = stage_;
            layer.viewCount = 2;
            layer.views = pv;
            rendered = true;
        }
    }
    const XrCompositionLayerBaseHeader* layers[1] = {(XrCompositionLayerBaseHeader*)&layer};
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = rendered ? 1 : 0;
    ei.layers = rendered ? layers : nullptr;
    xrEndFrame(session_, &ei);
}

void XrApp::shutdown() {
    for (auto& e : eyes_) {
        if (!e.fbos.empty()) glDeleteFramebuffers((GLsizei)e.fbos.size(), e.fbos.data());
        if (!e.depths.empty()) glDeleteRenderbuffers((GLsizei)e.depths.size(), e.depths.data());
        if (e.swapchain) xrDestroySwapchain(e.swapchain);
    }
    if (session_) xrDestroySession(session_);
    if (instance_) xrDestroyInstance(instance_);
    if (display_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface_) eglDestroySurface(display_, surface_);
        if (context_) eglDestroyContext(display_, context_);
        eglTerminate(display_);
    }
}
