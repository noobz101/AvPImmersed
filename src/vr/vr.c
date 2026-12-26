#define GL_GLEXT_PROTOTYPES

#include <stdio.h>
#include <string.h>

#define XR_USE_PLATFORM_XLIB
#define XR_USE_GRAPHICS_API_OPENGL
#include <X11/Xlib.h>
#include <GL/glx.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

static XrSession xr_session = XR_NULL_HANDLE;
static XrInstance xr_instance = XR_NULL_HANDLE;
static XrSystemId xr_sysid = XR_NULL_SYSTEM_ID;
static XrSpace xr_space = XR_NULL_HANDLE;

/* images shared with the headset */
static XrSwapchain xr_swapchain = XR_NULL_HANDLE;
static XrSwapchainImageOpenGLKHR images[8];
static GLuint fbo = 0;
static int swapW = 0, swapH = 0;

static int running = 0;
int vrStereo = 0;

static void create_session(void)
{
    /* find the opengl context the game is already using */
    Display *dpy = glXGetCurrentDisplay();
    GLXContext ctx = glXGetCurrentContext();
    if (!dpy || !ctx) { printf("VR: no GLX context\n"); return; }

    int id = 0, screen = 0, count = 0;
    glXQueryContext(dpy, ctx, GLX_FBCONFIG_ID, &id);
    glXQueryContext(dpy, ctx, GLX_SCREEN, &screen);
    int attribs[] = { GLX_FBCONFIG_ID, id, None };
    GLXFBConfig *configs = glXChooseFBConfig(dpy, screen, attribs, &count);
    if (!configs || !count) { printf("VR: no FB config\n"); return; }
    XVisualInfo *visual = glXGetVisualFromFBConfig(dpy, configs[0]);

    /* OpenXR requires asking this before creating a session */
    PFN_xrGetOpenGLGraphicsRequirementsKHR getReqs = NULL;
    xrGetInstanceProcAddr(xr_instance, "xrGetOpenGLGraphicsRequirementsKHR",
                          (PFN_xrVoidFunction *)&getReqs);
    XrGraphicsRequirementsOpenGLKHR reqs = { XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR };
    getReqs(xr_instance, xr_sysid, &reqs);

    XrGraphicsBindingOpenGLXlibKHR gl = { XR_TYPE_GRAPHICS_BINDING_OPENGL_XLIB_KHR };
    gl.xDisplay = dpy;
    gl.visualid = visual ? (uint32_t)visual->visualid : 0;
    gl.glxFBConfig = configs[0];
    gl.glxDrawable = glXGetCurrentDrawable();
    gl.glxContext = ctx;

    XrSessionCreateInfo si = { XR_TYPE_SESSION_CREATE_INFO };
    si.next = &gl;
    si.systemId = xr_sysid;
    XrResult r = xrCreateSession(xr_instance, &si, &xr_session);
    printf("VR: create session result %d\n", r);

    if (visual) XFree(visual);
    XFree(configs);
}

static int create_swapchain(int w, int h)
{
    if (xr_swapchain != XR_NULL_HANDLE)
        xrDestroySwapchain(xr_swapchain);
    xr_swapchain = XR_NULL_HANDLE;

    XrSwapchainCreateInfo ci = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                    XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    ci.format = GL_SRGB8_ALPHA8;
    ci.width = w;
    ci.height = h;
    ci.sampleCount = 1;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    XrResult r = xrCreateSwapchain(xr_session, &ci, &xr_swapchain);
    if (XR_FAILED(r)) { printf("VR: swapchain failed %d\n", r); return 0; }

    for (int i = 0; i < 8; i++)
        images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
    uint32_t n = 0;
    r = xrEnumerateSwapchainImages(xr_swapchain, 8, &n,
                                   (XrSwapchainImageBaseHeader *)images);
    if (XR_FAILED(r)) { printf("VR: swapchain images failed %d\n", r); return 0; }

    if (!fbo) glGenFramebuffers(1, &fbo);
    swapW = w;
    swapH = h;
    return 1;
}

/* copy the game window into the next headset image */
static void copy_window(void)
{
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
    xrAcquireSwapchainImage(xr_swapchain, &ai, &index);
    XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
    wi.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(xr_swapchain, &wi);

    /* remember the game's GL settings, copy, then put them back */
    GLint oldRead, oldDraw;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, images[index].image, 0);
    glBlitFramebuffer(0, 0, swapW, swapH, 0, 0, swapW, swapH,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);

    XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
    xrReleaseSwapchainImage(xr_swapchain, &ri);
}


void vr_frame(int w, int h)
{
    int stereo = vrStereo;
    vrStereo = 0;
    if (xr_session == XR_NULL_HANDLE) return;

    /* Read messages from the runtime */
    XrEventDataBuffer ev = { XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(xr_instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            XrSessionState s = ((XrEventDataSessionStateChanged *)&ev)->state;
            printf("VR: session state %d\n", s);
            if (s == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO };
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                running = XR_SUCCEEDED(xrBeginSession(xr_session, &bi));
            } else if (s == XR_SESSION_STATE_STOPPING) {
                xrEndSession(xr_session);
                running = 0;
            }
        }
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
    }
    if (!running) return;

    /* a fixed point in the room to hang the screen from */
    if (xr_space == XR_NULL_HANDLE) {
        XrReferenceSpaceCreateInfo sci = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
        sci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        sci.poseInReferenceSpace.orientation.w = 1.0f;
        xrCreateReferenceSpace(xr_session, &sci, &xr_space);
    }

    XrFrameState fs = { XR_TYPE_FRAME_STATE };
    if (XR_FAILED(xrWaitFrame(xr_session, NULL, &fs))) return;
    xrBeginFrame(xr_session, NULL);

    XrCompositionLayerQuad quads[2];
    const XrCompositionLayerBaseHeader *layers[2];
    uint32_t count = 0;

    if (fs.shouldRender &&
        ((xr_swapchain != XR_NULL_HANDLE && w == swapW && h == swapH) ||
         create_swapchain(w, h))) {
        copy_window();
        count = stereo ? 2 : 1;

        for (uint32_t i = 0; i < count; i++) {
            XrCompositionLayerQuad q = { XR_TYPE_COMPOSITION_LAYER_QUAD };
            q.space = xr_space;
            q.eyeVisibility = !stereo ? XR_EYE_VISIBILITY_BOTH
                              : i == 0 ? XR_EYE_VISIBILITY_LEFT
                                       : XR_EYE_VISIBILITY_RIGHT;
            q.subImage.swapchain = xr_swapchain;
            q.subImage.imageRect.offset.x = stereo ? (int)i * (w / 2) : 0;
            q.subImage.imageRect.extent.width = stereo ? w / 2 : w;
            q.subImage.imageRect.extent.height = h;
            q.pose.orientation.w = 1.0f;
            q.pose.position.z = -2.0f;   /* 2 m ahead */
            q.size.width = 3.0f;         /* 3 m wide */
            q.size.height = 3.0f * (float)h / (float)w;
            quads[i] = q;
            layers[i] = (const XrCompositionLayerBaseHeader *)&quads[i];
        }
    }

    XrFrameEndInfo end = { XR_TYPE_FRAME_END_INFO };
    end.displayTime = fs.predictedDisplayTime;
    end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    end.layerCount = count;
    end.layers = layers;
    xrEndFrame(xr_session, &end);
}

void vr_init(void)
{
    /* this line checks if the xr instance exists, if it does exist, it will exit the function. */
    if( xr_instance != XR_NULL_HANDLE )
        return;

    /* asks for features that i may need, this just says im using opengl */
    const char *extensions[] = { "XR_KHR_opengl_enable" };

    /* creates the XR instance info for later
    sets the name + extensions */
    XrInstanceCreateInfo ci = { XR_TYPE_INSTANCE_CREATE_INFO };
    strcpy(ci.applicationInfo.applicationName, "AvP: Immersed");
    ci.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = extensions;


    XrResult r = xrCreateInstance(&ci, &xr_instance);
    if(XR_FAILED(r)) {
        printf("VR: xrCreateInstance failed (%d)\n", r);
    }

    XrInstanceProperties p = {XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(xr_instance, &p);
    printf("VR: Runtime is %s\n", p.runtimeName);

    XrSystemGetInfo sysInfo = { XR_TYPE_SYSTEM_GET_INFO };
    sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = xrGetSystem(xr_instance, &sysInfo, &xr_sysid);
    if (XR_FAILED(r)) {
        printf("VR: No Headset (%d)\n", r);
        return;
    }
    printf("VR: Headset Found\n");

    create_session();
}
