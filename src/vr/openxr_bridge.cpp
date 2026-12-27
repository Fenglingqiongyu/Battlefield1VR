#include "vr/openxr_bridge.h"
#include "core/logger.h"
#include "game/bf1_camera_hook.h"
#include "game/bf1_skeleton_ik.h"
#include "hook/dx11_hook.h"
#include "hook/window_focus.h"
#include "input/infantry_controls.h"
#include "stereo/arm_ik.h"

#include <d3d10.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace bf1vr {

namespace {

DXGI_FORMAT MapTypelessToConcrete(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return fmt;
    }
}

DXGI_FORMAT MakeTypelessFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    default:
        return fmt;
    }
}

DXGI_FORMAT MakeUnormFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return fmt;
    }
}

DXGI_FORMAT ChooseSrvFormatForBackBuffer(DXGI_FORMAT bbFormat, DXGI_FORMAT scFormat) {
    if (bbFormat == DXGI_FORMAT_R8G8B8A8_TYPELESS) {
        return (scFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
            ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
            : DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    if (bbFormat == DXGI_FORMAT_B8G8R8A8_TYPELESS) {
        return (scFormat == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
            ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB
            : DXGI_FORMAT_B8G8R8A8_UNORM;
    }
    return MapTypelessToConcrete(bbFormat);
}

XrResult CreateSwapchainWithSampledFallback(
    XrSession session,
    XrSwapchainCreateInfo sci,
    XrSwapchain* outSwapchain) {
    sci.usageFlags =
        XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
        XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
        XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    XrResult res = xrCreateSwapchain(session, &sci, outSwapchain);
    if (XR_FAILED(res) || *outSwapchain == XR_NULL_HANDLE) {
        *outSwapchain = XR_NULL_HANDLE;
        sci.usageFlags =
            XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
            XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        res = xrCreateSwapchain(session, &sci, outSwapchain);
    }
    return res;
}

using PFN_D3DCompile = HRESULT(WINAPI*)(
    LPCVOID pSrcData,
    SIZE_T SrcDataSize,
    LPCSTR pSourceName,
    const D3D_SHADER_MACRO* pDefines,
    ID3DInclude* pInclude,
    LPCSTR pEntrypoint,
    LPCSTR pTarget,
    UINT Flags1,
    UINT Flags2,
    ID3DBlob** ppCode,
    ID3DBlob** ppErrorMsgs);

XrPosef IdentityPose() {
    XrPosef p{};
    p.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
    p.position = {0.0f, 0.0f, 0.0f};
    return p;
}

double QpcDeltaMs(LARGE_INTEGER start, LARGE_INTEGER end, LARGE_INTEGER freq) {
    if (freq.QuadPart == 0) {
        return 0.0;
    }
    return static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 /
           static_cast<double>(freq.QuadPart);
}

float ExtractYawFromQuat(const XrQuaternionf& q) {
    const float fwdX = -2.0f * (q.x * q.z + q.w * q.y);
    const float fwdZ = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    const float len = std::sqrt(fwdX * fwdX + fwdZ * fwdZ);
    if (len < 1e-4f) {
        return 0.0f;
    }
    return std::atan2(-fwdX / len, -fwdZ / len);
}

int g_expectedEye = 0;

constexpr float kPanelQuadWidth = 0.88f;
constexpr float kPanelQuadHeight = 0.66f;

float ComputePanelDistance(VRMode mode, float theaterDist) {
    if (mode == VRMode::Theater) {
        return std::max(0.55f, std::min(1.05f, theaterDist - 0.25f));
    }
    return 1.05f;
}

XrPosef ComputePanelPoseAhead(float distance, const XrPosef& headPose, VRMode mode, bool enable6DoF) {
    (void)enable6DoF;
    const float x = headPose.orientation.x;
    const float y = headPose.orientation.y;
    const float z = headPose.orientation.z;
    const float w = headPose.orientation.w;

    float fwdX = -2.0f * (x * z + w * y);
    float fwdZ = -(1.0f - 2.0f * (x * x + y * y));
    const float horizLen = std::sqrt(fwdX * fwdX + fwdZ * fwdZ);
    if (horizLen < 1e-4f) {
        fwdX = 0.0f;
        fwdZ = -1.0f;
    } else {
        fwdX /= horizLen;
        fwdZ /= horizLen;
    }
    const float yaw = std::atan2(-fwdX, -fwdZ);
    const float halfYaw = 0.5f * yaw;

    if (mode == VRMode::Theater) {
        XrPosef p{};
        p.orientation = {0.0f, std::sin(halfYaw), 0.0f, std::cos(halfYaw)};
        p.position = {
            headPose.position.x + fwdX * distance,
            headPose.position.y,
            headPose.position.z + fwdZ * distance,
        };
        return p;
    }

    // In 3DoF Projection mode, preserve clamped head pitch [-30, +30] deg so the panel spawns
    // directly in front of gaze, while anchoring at headPose.position in m_localSpace so
    // panelLayer and ctrlState.aimPos share the exact same coordinate origin.
    float dummyYaw = 0.0f, pitch = 0.0f, dummyRoll = 0.0f;
    ExtractYawPitchRollFromQuat({x, y, z, w}, dummyYaw, pitch, dummyRoll);
    constexpr float kMaxPitchRad = 0.52359878f;
    pitch = std::max(-kMaxPitchRad, std::min(kMaxPitchRad, pitch));

    const float cy = std::cos(halfYaw), sy = std::sin(halfYaw);
    const float cp = std::cos(0.5f * pitch), sp = std::sin(0.5f * pitch);
    const float cosP = std::cos(pitch);
    const float sinP = std::sin(pitch);

    const XrVector3f anchor = headPose.position;
    XrPosef p{};
    p.orientation = {cy * sp, sy * cp, -sy * sp, cy * cp};
    p.position = {
        anchor.x + fwdX * cosP * distance,
        anchor.y + sinP * distance,
        anchor.z + fwdZ * cosP * distance,
    };
    return p;
}

} // namespace

OpenXRBridge& OpenXRBridge::Instance() {
    static OpenXRBridge* instance = new OpenXRBridge();
    return *instance;
}

XrPosef OpenXRBridge::ComputeQuadPoseAheadLocked(float distance, const XrPosef& headPose) const {
    const float x = headPose.orientation.x;
    const float y = headPose.orientation.y;
    const float z = headPose.orientation.z;
    const float w = headPose.orientation.w;

    float fwdX = -2.0f * (x * z + w * y);
    float fwdZ = -(1.0f - 2.0f * (x * x + y * y));
    float len = std::sqrt(fwdX * fwdX + fwdZ * fwdZ);
    if (len < 1e-4f) {
        fwdX = 0.0f;
        fwdZ = -1.0f;
    } else {
        fwdX /= len;
        fwdZ /= len;
    }

    float yaw = std::atan2(-fwdX, -fwdZ);
    float halfYaw = 0.5f * yaw;

    XrPosef p{};
    p.orientation = {0.0f, std::sin(halfYaw), 0.0f, std::cos(halfYaw)};
    p.position = {
        headPose.position.x + fwdX * distance,
        headPose.position.y,
        headPose.position.z + fwdZ * distance,
    };
    return p;
}

void OpenXRBridge::UpdateTheaterPoseLocked(float theaterDistance, const XrPosef& headPose) {
    m_theaterPose = ComputeQuadPoseAheadLocked(theaterDistance, headPose);
    m_activeTheaterDist = theaterDistance;
    m_recenterPos = {headPose.position.x, headPose.position.y, headPose.position.z};
    m_recenterYaw = ExtractYawFromQuat(headPose.orientation);
}

bool OpenXRBridge::TryGetCurrentHeadPoseLocked(XrPosef& outPose) const {
    if (m_readyDisplayTime != 0 && m_viewSpace != XR_NULL_HANDLE && m_localSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(m_viewSpace, m_localSpace, m_readyDisplayTime, &loc)) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            outPose = loc.pose;
            return true;
        }
    }
    if (m_readyViewsValid) {
        XrPosef mid{};
        mid.orientation = m_readyViews[0].pose.orientation;
        mid.position = {
            0.5f * (m_readyViews[0].pose.position.x + m_readyViews[1].pose.position.x),
            0.5f * (m_readyViews[0].pose.position.y + m_readyViews[1].pose.position.y),
            0.5f * (m_readyViews[0].pose.position.z + m_readyViews[1].pose.position.z),
        };
        outPose = mid;
        return true;
    }
    outPose = IdentityPose();
    return false;
}

XrPosef OpenXRBridge::GetCurrentHeadPoseLocked() const {
    XrPosef p = IdentityPose();
    TryGetCurrentHeadPoseLocked(p);
    return p;
}

void OpenXRBridge::PublishHeadSampleFromViewsLocked(const XrView views[2]) {
    StereoHeadSample s{};
    s.valid = true;
    s.seq = ++m_headSeq;

    // Rotate relative HMD midpoint by -m_recenterYaw so 6DoF origin aligns with Recenter()
    // without doubling IPD (ComposeEyeTransform / ComposeHeadAimEyeTransform applies +/-0.5f * ipd).
    const float cosY = std::cos(-m_recenterYaw);
    const float sinY = std::sin(-m_recenterYaw);
    const XrVector3f rawMid{
        0.5f * (views[0].pose.position.x + views[1].pose.position.x),
        0.5f * (views[0].pose.position.y + views[1].pose.position.y),
        0.5f * (views[0].pose.position.z + views[1].pose.position.z),
    };
    s.rawMidPos = rawMid;
    const float dx = rawMid.x - m_recenterPos.x;
    const float dy = rawMid.y - m_recenterPos.y;
    const float dz = rawMid.z - m_recenterPos.z;
    const Vec3 relMidPos{
        dx * cosY + dz * sinY,
        dy,
        -dx * sinY + dz * cosY,
    };

    for (int i = 0; i < 2; ++i) {
        s.rawPose[i] = views[i].pose;
        s.rawFov[i] = views[i].fov;
        s.eyeOri[i] = {
            views[i].pose.orientation.x,
            views[i].pose.orientation.y,
            views[i].pose.orientation.z,
            views[i].pose.orientation.w,
        };
        s.eyePos[i] = relMidPos;
        s.eyeFov[i] = {
            views[i].fov.angleLeft,
            views[i].fov.angleRight,
            views[i].fov.angleUp,
            views[i].fov.angleDown,
        };
    }

    std::lock_guard<std::mutex> slock(m_sampleMutex);
    m_headSample = s;
}

bool OpenXRBridge::GetLatestHeadSample(StereoHeadSample& out) const {
    std::lock_guard<std::mutex> slock(m_sampleMutex);
    out = m_headSample;
    return out.valid;
}

void OpenXRBridge::PushRenderedEyeSample(const RenderedEyeSample& sample) {
    std::lock_guard<std::mutex> slock(m_sampleMutex);
    if (m_eyeQueue.size() >= 16) {
        m_eyeQueue.pop_front();
    }
    m_eyeQueue.push_back(sample);
}

bool OpenXRBridge::PopRenderedEyeSample(RenderedEyeSample& out, int maxDepth) {
    if (maxDepth < 1) maxDepth = 1;
    std::lock_guard<std::mutex> slock(m_sampleMutex);
    while (m_eyeQueue.size() > static_cast<size_t>(maxDepth)) {
        m_eyeQueue.pop_front();
    }
    if (m_eyeQueue.empty()) {
        return false;
    }
    auto it = m_eyeQueue.begin();
    while (it != m_eyeQueue.end() && it->eyeIndex != g_expectedEye) {
        ++it;
    }
    if (it != m_eyeQueue.end()) {
        m_eyeQueue.erase(m_eyeQueue.begin(), it);
        out = m_eyeQueue.front();
        m_eyeQueue.pop_front();
    } else {
        out = m_eyeQueue.back();
        m_eyeQueue.clear();
    }
    g_expectedEye = (out.eyeIndex == 1) ? 0 : 1;
    return true;
}

void OpenXRBridge::ClearRenderedEyeQueue() {
    std::lock_guard<std::mutex> slock(m_sampleMutex);
    m_eyeQueue.clear();
    g_expectedEye = 0;
}

size_t OpenXRBridge::GetEyeQueueDepth() const {
    std::lock_guard<std::mutex> slock(m_sampleMutex);
    return m_eyeQueue.size();
}

bool OpenXRBridge::TryInit(ID3D11Device* device, const Config& cfg) {
    if (!device) {
        return false;
    }
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }

    const char* extensions[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    std::snprintf(ici.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "Battfield1VR");
    ici.applicationInfo.applicationVersion = 1;
    std::snprintf(ici.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "FrostbiteProxy");
    ici.applicationInfo.engineVersion = 1;
    ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ici.enabledExtensionCount = 1;
    ici.enabledExtensionNames = extensions;

    // Run xrCreateInstance + xrGetSystem BEFORE acquiring m_xrMutex so a slow/unavailable
    // OpenXR runtime never stalls the game's render/UI thread.
    XrInstance localInstance = XR_NULL_HANDLE;
    XrResult res = xrCreateInstance(&ici, &localInstance);
    if (XR_FAILED(res) || localInstance == XR_NULL_HANDLE) {
        LOG_WARN("OpenXR: xrCreateInstance failed (%d); staying in 2D fallback", static_cast<int>(res));
        return false;
    }
    if (m_stopInit.load(std::memory_order_acquire)) {
        xrDestroyInstance(localInstance);
        return false;
    }

    XrSystemId localSystemId = XR_NULL_SYSTEM_ID;
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    res = xrGetSystem(localInstance, &sgi, &localSystemId);
    if (XR_FAILED(res) || localSystemId == XR_NULL_SYSTEM_ID) {
        LOG_WARN("OpenXR: xrGetSystem(HMD) failed (%d); staying in 2D fallback", static_cast<int>(res));
        xrDestroyInstance(localInstance);
        return false;
    }
    if (m_stopInit.load(std::memory_order_acquire)) {
        xrDestroyInstance(localInstance);
        return false;
    }

    std::lock_guard<std::mutex> lock(m_xrMutex);
    if (m_initialized.load(std::memory_order_acquire) || m_stopInit.load(std::memory_order_acquire)) {
        xrDestroyInstance(localInstance);
        return m_initialized.load(std::memory_order_acquire);
    }

    m_instance = localInstance;
    m_systemId = localSystemId;
    m_mode.store(cfg.startInTheater ? VRMode::Theater : VRMode::Projection, std::memory_order_release);
    m_theaterDistance = cfg.theaterDistance;
    m_activeTheaterDist = cfg.theaterDistance;
    m_initialRecenterDone = false;
    m_pendingAutoRecenter = false;
    m_seatedUniverseSettled = false;
    m_hasPrevTrackedHeadPos = false;
    m_prevTrackedHeadPos = {};
    m_sessionRunningElapsedSec = 0.0f;
    m_glideActive = false;
    UpdateTheaterPoseLocked(m_theaterDistance, IdentityPose());
    m_sliceSubmitted[0] = false;
    m_sliceSubmitted[1] = false;

    XrSystemProperties sysProps{XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_SUCCEEDED(xrGetSystemProperties(m_instance, m_systemId, &sysProps))) {
        m_systemName = sysProps.systemName;
        m_maxLayerCount = std::max<uint32_t>(1, sysProps.graphicsProperties.maxLayerCount);
    } else {
        m_systemName = "Unknown OpenXR HMD";
        m_maxLayerCount = 1;
    }

    uint32_t viewCount = 0;
    XrViewConfigurationView viewConfigs[2] = {
        {XR_TYPE_VIEW_CONFIGURATION_VIEW},
        {XR_TYPE_VIEW_CONFIGURATION_VIEW},
    };
    if (XR_SUCCEEDED(xrEnumerateViewConfigurationViews(
            m_instance, m_systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &viewCount, viewConfigs)) &&
        viewCount > 0) {
        m_recWidth = viewConfigs[0].recommendedImageRectWidth;
        m_recHeight = viewConfigs[0].recommendedImageRectHeight;
    }

    PFN_xrGetD3D11GraphicsRequirementsKHR pfnGetReqs = nullptr;
    res = xrGetInstanceProcAddr(
        m_instance,
        "xrGetD3D11GraphicsRequirementsKHR",
        reinterpret_cast<PFN_xrVoidFunction*>(&pfnGetReqs));
    if (XR_FAILED(res) || !pfnGetReqs) {
        LOG_ERR("OpenXR: xrGetInstanceProcAddr(xrGetD3D11GraphicsRequirementsKHR) failed (%d)", static_cast<int>(res));
        DestroyOpenXRLocked();
        return false;
    }

    XrGraphicsRequirementsD3D11KHR gfxReqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    res = pfnGetReqs(m_instance, m_systemId, &gfxReqs);
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR: xrGetD3D11GraphicsRequirementsKHR failed (%d)", static_cast<int>(res));
        DestroyOpenXRLocked();
        return false;
    }

    if (device->GetFeatureLevel() < gfxReqs.minFeatureLevel) {
        LOG_ERR("OpenXR: D3D11 feature level 0x%x < required 0x%x",
                static_cast<unsigned>(device->GetFeatureLevel()),
                static_cast<unsigned>(gfxReqs.minFeatureLevel));
        DestroyOpenXRLocked();
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgiDev))) && dxgiDev) {
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC ad{};
            if (SUCCEEDED(adapter->GetDesc(&ad))) {
                char adName[128] = {};
                WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, adName, sizeof(adName), nullptr, nullptr);
                LOG_INFO("OpenXR: D3D11 Adapter='%s' LUID=%08lX:%08lX (req=%08lX:%08lX)",
                         adName,
                         ad.AdapterLuid.HighPart, ad.AdapterLuid.LowPart,
                         gfxReqs.adapterLuid.HighPart, gfxReqs.adapterLuid.LowPart);
                if (std::memcmp(&ad.AdapterLuid, &gfxReqs.adapterLuid, sizeof(LUID)) != 0) {
                    LOG_ERR("OpenXR: D3D11 AdapterLuid mismatch; falling back to 2D");
                    DestroyOpenXRLocked();
                    return false;
                }
            }
        }
    }

    UINT creationFlags = device->GetCreationFlags();
    bool isSingleThreaded = (creationFlags & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0;
    LOG_INFO("OpenXR: D3D11 creationFlags=0x%X (singleThreaded=%d)",
             creationFlags, isSingleThreaded ? 1 : 0);
    if (!isSingleThreaded) {
        Microsoft::WRL::ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&mt))) && mt) {
            BOOL prevMt = mt->SetMultithreadProtected(TRUE);
            LOG_INFO("OpenXR: ID3D10Multithread::SetMultithreadProtected(TRUE) prev=%d", prevMt ? 1 : 0);
        }
    }

    XrGraphicsBindingD3D11KHR d3d11Binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
    d3d11Binding.device = device;

    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &d3d11Binding;
    sci.systemId = m_systemId;

    res = xrCreateSession(m_instance, &sci, &m_session);
    if (XR_FAILED(res) || m_session == XR_NULL_HANDLE) {
        LOG_WARN("OpenXR: xrCreateSession failed (%d); staying in 2D fallback", static_cast<int>(res));
        m_session = XR_NULL_HANDLE;
        DestroyOpenXRLocked();
        return false;
    }

    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    rsci.poseInReferenceSpace = IdentityPose();
    res = xrCreateReferenceSpace(m_session, &rsci, &m_localSpace);
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR: xrCreateReferenceSpace(LOCAL) failed (%d)", static_cast<int>(res));
        DestroyOpenXRLocked();
        return false;
    }

    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    rsci.poseInReferenceSpace = IdentityPose();
    res = xrCreateReferenceSpace(m_session, &rsci, &m_viewSpace);
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR: xrCreateReferenceSpace(VIEW) failed (%d)", static_cast<int>(res));
        DestroyOpenXRLocked();
        return false;
    }

    uint32_t fmtCount = 0;
    if (XR_SUCCEEDED(xrEnumerateSwapchainFormats(m_session, 0, &fmtCount, nullptr)) && fmtCount > 0) {
        m_supportedFormats.resize(fmtCount);
        xrEnumerateSwapchainFormats(m_session, fmtCount, &fmtCount, m_supportedFormats.data());
    }

    m_device = device;
    m_device->GetImmediateContext(&m_context);
    if (!m_context) {
        LOG_ERR("OpenXR: GetImmediateContext returned null");
        DestroyOpenXRLocked();
        return false;
    }

    m_input.Init(m_instance, m_session);
    m_panel.Init();
    m_theaterUi.Init(cfg.theaterShortcuts);
    m_panelPose = ComputePanelPoseAhead(
        ComputePanelDistance(m_mode.load(std::memory_order_acquire), m_activeTheaterDist),
        IdentityPose(),
        m_mode.load(std::memory_order_acquire),
        cfg.enable6DoFTranslation);

    m_sessionState = XR_SESSION_STATE_IDLE;
    m_sessionRunning.store(false, std::memory_order_release);
    m_stopWaiter.store(false, std::memory_order_release);
    m_frameReady = false;
    m_readyShouldRender = false;
    m_readyViewsValid = false;
    QueryPerformanceCounter(&m_statsStartQpc);
    QueryPerformanceCounter(&m_lastInputQpc);

    m_waiterThread = CreateThread(nullptr, 0, WaiterThreadProc, this, 0, nullptr);
    if (!m_waiterThread) {
        LOG_ERR("OpenXR: CreateThread(Waiter) failed (%lu)", GetLastError());
        DestroyOpenXRLocked();
        return false;
    }

    m_initialized.store(true, std::memory_order_release);
    LOG_INFO("OpenXR initialized | System: %s | Rec: %ux%u | maxLayers=%u | Mode: %s",
             m_systemName.c_str(),
             m_recWidth,
             m_recHeight,
             m_maxLayerCount,
             m_mode.load(std::memory_order_acquire) == VRMode::Theater ? "Theater" : "Projection");
    return true;
}

void OpenXRBridge::TryInitAsync(ID3D11Device* device, const Config& cfg) {
    if (!device ||
        m_initialized.load(std::memory_order_acquire) ||
        m_stopInit.load(std::memory_order_acquire)) {
        return;
    }
    if (m_initInProgress.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    struct AsyncInitArgs {
        OpenXRBridge* bridge = nullptr;
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        Config cfg;
    };
    auto* args = new AsyncInitArgs{this, device, cfg};
    if (m_initThread) {
        CloseHandle(m_initThread);
        m_initThread = nullptr;
    }
    m_initThread = CreateThread(
        nullptr,
        0,
        [](LPVOID param) -> DWORD {
            std::unique_ptr<AsyncInitArgs> a(static_cast<AsyncInitArgs*>(param));
            a->bridge->TryInit(a->device.Get(), a->cfg);
            a->bridge->m_initInProgress.store(false, std::memory_order_release);
            return 0;
        },
        args,
        0,
        nullptr);
    if (!m_initThread) {
        delete args;
        m_initInProgress.store(false, std::memory_order_release);
        LOG_WARN("OpenXR: CreateThread(AsyncInit) failed (%lu)", GetLastError());
    } else {
        LOG_INFO("OpenXR: started asynchronous OpenXR initialization thread");
    }
}

DWORD WINAPI OpenXRBridge::WaiterThreadProc(LPVOID param) {
    static_cast<OpenXRBridge*>(param)->RunWaiterLoop();
    return 0;
}

void OpenXRBridge::RunWaiterLoop() {
    while (!m_stopWaiter.load(std::memory_order_acquire)) {
        XrSession session = XR_NULL_HANDLE;
        XrSpace localSpace = XR_NULL_HANDLE;
        {
            std::unique_lock<std::mutex> lock(m_xrMutex);
            m_waiterCv.wait(lock, [this]() {
                return m_stopWaiter.load(std::memory_order_acquire) ||
                       (m_sessionRunning.load(std::memory_order_acquire) && !m_frameReady);
            });
            if (m_stopWaiter.load(std::memory_order_acquire)) {
                break;
            }
            session = m_session;
            localSpace = m_localSpace;
        }

        if (session == XR_NULL_HANDLE) {
            Sleep(10);
            continue;
        }

        XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState frameState{XR_TYPE_FRAME_STATE};
        XrResult waitRes = xrWaitFrame(session, &waitInfo, &frameState);
        if (XR_FAILED(waitRes)) {
            Sleep(10);
            continue;
        }

        std::lock_guard<std::mutex> lock(m_xrMutex);
        if (m_stopWaiter.load(std::memory_order_acquire) ||
            !m_sessionRunning.load(std::memory_order_acquire) ||
            m_session != session) {
            continue;
        }

        m_readyDisplayTime = frameState.predictedDisplayTime;
        m_readyShouldRender = (frameState.shouldRender == XR_TRUE);
        m_readyViewsValid = false;

        if (m_readyShouldRender) {
            XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
            locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locateInfo.displayTime = frameState.predictedDisplayTime;
            locateInfo.space = localSpace;

            XrViewState viewState{XR_TYPE_VIEW_STATE};
            XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            uint32_t viewCount = 0;
            XrResult locRes = xrLocateViews(session, &locateInfo, &viewState, 2, &viewCount, views);

            if (XR_SUCCEEDED(locRes) && viewCount >= 2 &&
                (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) &&
                (viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
                m_readyViews[0] = views[0];
                m_readyViews[1] = views[1];
                m_readyViewsValid = true;
                PublishHeadSampleFromViewsLocked(views);
            }
        }
        m_frameReady = true;
    }
}

void OpenXRBridge::PollEventsLocked() {
    if (m_instance == XR_NULL_HANDLE) {
        return;
    }

    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(m_instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
            m_sessionState = sc->state;
            LOG_INFO("OpenXR: session state -> %d", static_cast<int>(m_sessionState));

            switch (m_sessionState) {
            case XR_SESSION_STATE_READY: {
                XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
                sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                XrResult res = xrBeginSession(m_session, &sbi);
                if (XR_SUCCEEDED(res)) {
                    m_sessionRunning.store(true, std::memory_order_release);
                    m_sessionRunningElapsedSec = 0.0f;
                    m_hasPrevTrackedHeadPos = false;
                    m_seatedUniverseSettled = false;
                    m_frameReady = false;
                    m_waiterCv.notify_all();
                } else {
                    LOG_ERR("OpenXR: xrBeginSession failed (%d)", static_cast<int>(res));
                }
                break;
            }
            case XR_SESSION_STATE_STOPPING:
                m_sessionRunning.store(false, std::memory_order_release);
                m_frameReady = false;
                InfantryControls::Instance().ReleaseAll();
                xrEndSession(m_session);
                break;
            case XR_SESSION_STATE_EXITING:
            case XR_SESSION_STATE_LOSS_PENDING:
                m_sessionRunning.store(false, std::memory_order_release);
                m_frameReady = false;
                m_initialized.store(false, std::memory_order_release);
                InfantryControls::Instance().ReleaseAll();
                LOG_WARN("OpenXR: session exiting/lost; falling back to 2D");
                break;
            default:
                break;
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            m_pendingAutoRecenter = true;
            LOG_INFO("OpenXR: reference space change pending -> scheduling auto-recenter");
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

DXGI_FORMAT OpenXRBridge::ChooseSwapchainFormatLocked(DXGI_FORMAT bbFormat) const {
    DXGI_FORMAT concrete = MapTypelessToConcrete(bbFormat);
    auto isSupported = [this](DXGI_FORMAT f) {
        return std::find(m_supportedFormats.begin(), m_supportedFormats.end(), static_cast<int64_t>(f)) !=
               m_supportedFormats.end();
    };

    if (concrete == DXGI_FORMAT_R8G8B8A8_UNORM || concrete == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
        if (isSupported(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        if (isSupported(DXGI_FORMAT_R8G8B8A8_UNORM)) return DXGI_FORMAT_R8G8B8A8_UNORM;
    } else if (concrete == DXGI_FORMAT_B8G8R8A8_UNORM || concrete == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        if (isSupported(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if (isSupported(DXGI_FORMAT_B8G8R8A8_UNORM)) return DXGI_FORMAT_B8G8R8A8_UNORM;
    } else if (concrete == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        if (isSupported(DXGI_FORMAT_R16G16B16A16_FLOAT)) return DXGI_FORMAT_R16G16B16A16_FLOAT;
    } else if (concrete == DXGI_FORMAT_R10G10B10A2_UNORM) {
        if (isSupported(DXGI_FORMAT_R10G10B10A2_UNORM)) return DXGI_FORMAT_R10G10B10A2_UNORM;
    }

    if (isSupported(concrete)) {
        return concrete;
    }
    if (!m_supportedFormats.empty()) {
        return static_cast<DXGI_FORMAT>(m_supportedFormats[0]);
    }
    return concrete;
}

void OpenXRBridge::DestroySwapchainLocked() {
    m_eyeRtv[0].Reset();
    m_eyeRtv[1].Reset();
    m_eyeRtvUnorm[0].Reset();
    m_eyeRtvUnorm[1].Reset();
    m_eyeTex[0].Reset();
    m_eyeTex[1].Reset();
    if (m_swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_swapchain);
        m_swapchain = XR_NULL_HANDLE;
    }
    m_swapchainImages.clear();
    m_scWidth = 0;
    m_scHeight = 0;
    m_scFormat = DXGI_FORMAT_UNKNOWN;
    m_bbFormat = DXGI_FORMAT_UNKNOWN;
    m_bbSampleCount = 0;
    m_sliceSubmitted[0] = false;
    m_sliceSubmitted[1] = false;
}

void OpenXRBridge::DestroyTheaterSwapchainLocked() {
    m_theaterRtv.Reset();
    m_theaterRtvUnorm.Reset();
    m_theaterTex.Reset();
    if (m_theaterSwapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_theaterSwapchain);
        m_theaterSwapchain = XR_NULL_HANDLE;
    }
    m_theaterImages.clear();
    m_theaterScWidth = 0;
    m_theaterScHeight = 0;
    m_theaterScFormat = DXGI_FORMAT_UNKNOWN;
    m_theaterResTier = -1;
    m_theaterTexValid = false;
}

void OpenXRBridge::ReleaseBackBufferResolveLocked() {
    m_resolveSrv.Reset();
    m_resolveTex.Reset();
    m_resolveWidth = 0;
    m_resolveHeight = 0;
    m_resolveFormat = DXGI_FORMAT_UNKNOWN;
}

void OpenXRBridge::DestroyBlitResourcesLocked() {
    ReleaseBackBufferResolveLocked();
    m_blitVs.Reset();
    m_blitPs.Reset();
    m_blitSampler.Reset();
    m_blitRasterState.Reset();
    m_blitDepthState.Reset();
    m_blitInitFailed = false;
}

void OpenXRBridge::DestroyCursorSwapchainLocked() {
    if (m_cursorSwapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_cursorSwapchain);
        m_cursorSwapchain = XR_NULL_HANDLE;
    }
    m_cursorImages.clear();
    m_cursorUploaded = false;
}

void OpenXRBridge::DestroyPanelSwapchainLocked() {
    if (m_panelSwapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_panelSwapchain);
        m_panelSwapchain = XR_NULL_HANDLE;
    }
    m_panelImages.clear();
}

void OpenXRBridge::DestroyTheaterUiSwapchainsLocked() {
    if (m_dockSwapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_dockSwapchain);
        m_dockSwapchain = XR_NULL_HANDLE;
    }
    m_dockImages.clear();
    if (m_kbdSwapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(m_kbdSwapchain);
        m_kbdSwapchain = XR_NULL_HANDLE;
    }
    m_kbdImages.clear();
}

void OpenXRBridge::DestroyOpenXRLocked() {
    m_theaterUi.ReleaseAllSwitches();
    m_input.ReleaseTheaterMouse();
    m_input.Shutdown();
    m_panel.Shutdown();
    m_theaterUi.Shutdown();
    DestroyTheaterUiSwapchainsLocked();
    DestroyPanelSwapchainLocked();
    DestroyCursorSwapchainLocked();
    DestroyTheaterSwapchainLocked();
    DestroySwapchainLocked();
    DestroyBlitResourcesLocked();
    if (m_viewSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_viewSpace);
        m_viewSpace = XR_NULL_HANDLE;
    }
    if (m_localSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_localSpace);
        m_localSpace = XR_NULL_HANDLE;
    }
    if (m_session != XR_NULL_HANDLE) {
        if (m_sessionRunning.load(std::memory_order_acquire)) {
            xrEndSession(m_session);
        }
        xrDestroySession(m_session);
        m_session = XR_NULL_HANDLE;
    }
    if (m_instance != XR_NULL_HANDLE) {
        xrDestroyInstance(m_instance);
        m_instance = XR_NULL_HANDLE;
    }
    m_systemId = XR_NULL_SYSTEM_ID;
    m_sessionRunning.store(false, std::memory_order_release);
    m_sessionState = XR_SESSION_STATE_UNKNOWN;
    m_frameReady = false;
    m_readyShouldRender = false;
    m_readyViewsValid = false;
    QueryPerformanceCounter(&m_statsStartQpc);
    QueryPerformanceCounter(&m_lastInputQpc);
    m_supportedFormats.clear();
    m_context.Reset();
    m_device.Reset();
}

bool OpenXRBridge::EnsureSwapchainLocked(const D3D11_TEXTURE2D_DESC& bbDesc) {
    const uint32_t targetW = (m_recWidth > 0) ? m_recWidth : 1440;
    const uint32_t targetH = (m_recHeight > 0) ? m_recHeight : 1440;
    DXGI_FORMAT desiredFmt = ChooseSwapchainFormatLocked(bbDesc.Format);
    if (m_swapchain != XR_NULL_HANDLE &&
        m_scWidth == targetW &&
        m_scHeight == targetH &&
        m_scFormat == desiredFmt) {
        m_bbFormat = bbDesc.Format;
        m_bbSampleCount = bbDesc.SampleDesc.Count;
        return true;
    }

    DestroySwapchainLocked();

    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.format = static_cast<int64_t>(desiredFmt);
    sci.sampleCount = 1;
    sci.width = targetW;
    sci.height = targetH;
    sci.faceCount = 1;
    sci.arraySize = 2; // Slice 0=Left, Slice 1=Right
    sci.mipCount = 1;

    XrResult res = CreateSwapchainWithSampledFallback(m_session, sci, &m_swapchain);
    if (XR_FAILED(res) || m_swapchain == XR_NULL_HANDLE) {
        LOG_ERR("OpenXR: xrCreateSwapchain(%ux%u, fmt=%d, array=2) failed (%d)",
                targetW, targetH, static_cast<int>(desiredFmt), static_cast<int>(res));
        m_swapchain = XR_NULL_HANDLE;
        return false;
    }

    uint32_t imgCount = 0;
    res = xrEnumerateSwapchainImages(m_swapchain, 0, &imgCount, nullptr);
    if (XR_FAILED(res) || imgCount == 0) {
        LOG_ERR("OpenXR: xrEnumerateSwapchainImages count failed (%d)", static_cast<int>(res));
        DestroySwapchainLocked();
        return false;
    }

    m_swapchainImages.assign(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    res = xrEnumerateSwapchainImages(
        m_swapchain,
        imgCount,
        &imgCount,
        reinterpret_cast<XrSwapchainImageBaseHeader*>(m_swapchainImages.data()));
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR: xrEnumerateSwapchainImages failed (%d)", static_cast<int>(res));
        DestroySwapchainLocked();
        return false;
    }

    m_scWidth = targetW;
    m_scHeight = targetH;
    m_scFormat = desiredFmt;
    m_bbFormat = bbDesc.Format;
    m_bbSampleCount = bbDesc.SampleDesc.Count;

    const DXGI_FORMAT eyeTexFormat = MakeTypelessFormat(m_scFormat);
    const DXGI_FORMAT unormFmt = MakeUnormFormat(m_scFormat);

    // Persistent per-eye staging textures sized to m_recWidth x m_recHeight
    D3D11_TEXTURE2D_DESC eyeDesc{};
    eyeDesc.Width = m_scWidth;
    eyeDesc.Height = m_scHeight;
    eyeDesc.MipLevels = 1;
    eyeDesc.ArraySize = 1;
    eyeDesc.Format = eyeTexFormat;
    eyeDesc.SampleDesc.Count = 1;
    eyeDesc.SampleDesc.Quality = 0;
    eyeDesc.Usage = D3D11_USAGE_DEFAULT;
    eyeDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    for (int i = 0; i < 2; ++i) {
        HRESULT hrEye = m_device->CreateTexture2D(&eyeDesc, nullptr, &m_eyeTex[i]);
        if (FAILED(hrEye) || !m_eyeTex[i]) {
            LOG_ERR("OpenXR: CreateTexture2D(m_eyeTex[%d]) failed hr=0x%08X", i, static_cast<unsigned>(hrEye));
            DestroySwapchainLocked();
            return false;
        }
        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format = m_scFormat;
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        HRESULT hrRtv = m_device->CreateRenderTargetView(m_eyeTex[i].Get(), &rtvDesc, &m_eyeRtv[i]);
        if (FAILED(hrRtv) || !m_eyeRtv[i]) {
            LOG_ERR("OpenXR: CreateRenderTargetView(m_eyeRtv[%d]) failed hr=0x%08X", i, static_cast<unsigned>(hrRtv));
            DestroySwapchainLocked();
            return false;
        }
        if (unormFmt != m_scFormat) {
            rtvDesc.Format = unormFmt;
            m_device->CreateRenderTargetView(m_eyeTex[i].Get(), &rtvDesc, &m_eyeRtvUnorm[i]);
        }
    }

    LOG_INFO("OpenXR Swapchain: %ux%u (VR rec=%ux%u) | bb=%ux%u fmt=%d -> xrFmt=%d | MSAA=%ux | array=2 | images=%u",
             m_scWidth, m_scHeight, m_recWidth, m_recHeight,
             bbDesc.Width, bbDesc.Height, static_cast<int>(bbDesc.Format),
             static_cast<int>(m_scFormat), m_bbSampleCount, imgCount);
    return true;
}

bool OpenXRBridge::EnsureTheaterSwapchainLocked(
    const D3D11_TEXTURE2D_DESC& bbDesc,
    float settledDist,
    float baseQuadH,
    float quadAspect,
    bool allowResize) {
    if (m_session == XR_NULL_HANDLE || !m_device) {
        return false;
    }

    const DXGI_FORMAT desiredFmt = ChooseSwapchainFormatLocked(bbDesc.Format);
    const float effEyeH = static_cast<float>(
        std::min<uint32_t>((m_recHeight > 0) ? m_recHeight : 2160u, 2200u));
    float tanSpanY = 2.28f;
    if (m_readyViewsValid) {
        tanSpanY = std::max(
            0.5f,
            std::tan(m_readyViews[0].fov.angleUp) - std::tan(m_readyViews[0].fov.angleDown));
    }
    const float focalPxY = effEyeH / tanSpanY;
    const float safeDist = std::max(0.80f, settledDist);
    const float safeQuadH = std::max(0.25f, baseQuadH);
    const float projPxH = (safeQuadH / safeDist) * focalPxY;
    const float maxSafeH = 0.88f * projPxH;

    static constexpr float kTierThresholds[4] = {520.0f, 740.0f, 1000.0f, 1320.0f};
    static constexpr UINT kTierHeights[5] = {450u, 648u, 828u, 1080u, 1296u};

    int desiredTier = 0;
    for (int b = 0; b < 4; ++b) {
        if (maxSafeH >= kTierThresholds[b]) {
            desiredTier = b + 1;
        }
    }

    if (m_theaterSwapchain != XR_NULL_HANDLE && m_theaterResTier >= 0 && m_theaterResTier <= 4) {
        if (m_glideActive || (!allowResize && m_theaterScFormat == desiredFmt)) {
            desiredTier = m_theaterResTier;
        } else if (desiredTier == m_theaterResTier + 1 &&
                   maxSafeH < kTierThresholds[m_theaterResTier] + 20.0f) {
            desiredTier = m_theaterResTier;
        } else if (desiredTier == m_theaterResTier - 1 &&
                   maxSafeH >= kTierThresholds[m_theaterResTier - 1] - 20.0f) {
            desiredTier = m_theaterResTier;
        }
    }

    const float safeAspect = (quadAspect > 0.25f && quadAspect < 8.0f) ? quadAspect : (16.0f / 9.0f);
    const UINT targetH = kTierHeights[desiredTier];
    const UINT targetW = std::max<UINT>(
        320u,
        (static_cast<UINT>(std::lround(static_cast<double>(targetH) * static_cast<double>(safeAspect))) + 1u) & ~1u);

    if (m_theaterSwapchain != XR_NULL_HANDLE &&
        m_theaterScWidth == targetW &&
        m_theaterScHeight == targetH &&
        m_theaterScFormat == desiredFmt) {
        m_bbFormat = bbDesc.Format;
        m_bbSampleCount = bbDesc.SampleDesc.Count;
        return true;
    }

    DestroyTheaterSwapchainLocked();

    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.format = static_cast<int64_t>(desiredFmt);
    sci.sampleCount = 1;
    sci.width = targetW;
    sci.height = targetH;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;

    XrResult res = CreateSwapchainWithSampledFallback(m_session, sci, &m_theaterSwapchain);
    if (XR_FAILED(res) || m_theaterSwapchain == XR_NULL_HANDLE) {
        LOG_ERR("OpenXR: xrCreateSwapchain(Theater %ux%u, fmt=%d, array=1) failed (%d)",
                targetW, targetH, static_cast<int>(desiredFmt), static_cast<int>(res));
        m_theaterSwapchain = XR_NULL_HANDLE;
        return false;
    }

    uint32_t imgCount = 0;
    res = xrEnumerateSwapchainImages(m_theaterSwapchain, 0, &imgCount, nullptr);
    if (XR_FAILED(res) || imgCount == 0) {
        LOG_ERR("OpenXR: xrEnumerateSwapchainImages(Theater) count failed (%d)", static_cast<int>(res));
        DestroyTheaterSwapchainLocked();
        return false;
    }

    m_theaterImages.assign(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    res = xrEnumerateSwapchainImages(
        m_theaterSwapchain,
        imgCount,
        &imgCount,
        reinterpret_cast<XrSwapchainImageBaseHeader*>(m_theaterImages.data()));
    if (XR_FAILED(res)) {
        LOG_ERR("OpenXR: xrEnumerateSwapchainImages(Theater) failed (%d)", static_cast<int>(res));
        DestroyTheaterSwapchainLocked();
        return false;
    }

    const DXGI_FORMAT texFmt = MakeTypelessFormat(desiredFmt);
    const DXGI_FORMAT unormFmt = MakeUnormFormat(desiredFmt);

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = targetW;
    texDesc.Height = targetH;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = texFmt;
    texDesc.SampleDesc.Count = 1;
    texDesc.SampleDesc.Quality = 0;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    HRESULT hrTex = m_device->CreateTexture2D(&texDesc, nullptr, &m_theaterTex);
    if (FAILED(hrTex) || !m_theaterTex) {
        LOG_ERR("OpenXR: CreateTexture2D(m_theaterTex) failed hr=0x%08X", static_cast<unsigned>(hrTex));
        DestroyTheaterSwapchainLocked();
        return false;
    }

    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = desiredFmt;
    rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    HRESULT hrRtv = m_device->CreateRenderTargetView(m_theaterTex.Get(), &rtvDesc, &m_theaterRtv);
    if (FAILED(hrRtv) || !m_theaterRtv) {
        LOG_ERR("OpenXR: CreateRenderTargetView(m_theaterRtv) failed hr=0x%08X", static_cast<unsigned>(hrRtv));
        DestroyTheaterSwapchainLocked();
        return false;
    }
    if (unormFmt != desiredFmt) {
        rtvDesc.Format = unormFmt;
        m_device->CreateRenderTargetView(m_theaterTex.Get(), &rtvDesc, &m_theaterRtvUnorm);
    }

    m_theaterScWidth = targetW;
    m_theaterScHeight = targetH;
    m_theaterScFormat = desiredFmt;
    m_theaterResTier = desiredTier;
    m_bbFormat = bbDesc.Format;
    m_bbSampleCount = bbDesc.SampleDesc.Count;

    LOG_INFO("OpenXR Theater Swapchain: %ux%u (tier=%d, maxSafeH=%.1f, dist=%.2fm) | fmt=%d | array=1 | images=%u",
             m_theaterScWidth, m_theaterScHeight, m_theaterResTier, maxSafeH, safeDist,
             static_cast<int>(m_theaterScFormat), imgCount);
    return true;
}

bool OpenXRBridge::EnsureBlitResourcesLocked() {
    if (m_blitVs && m_blitPs && m_blitSampler && m_blitRasterState && m_blitDepthState) {
        return true;
    }
    if (m_blitInitFailed || !m_device) {
        return false;
    }

    HMODULE d3dCompiler = GetModuleHandleW(L"d3dcompiler_47.dll");
    if (!d3dCompiler) {
        d3dCompiler = LoadLibraryW(L"d3dcompiler_47.dll");
    }
    if (!d3dCompiler) {
        LOG_ERR("OpenXR Blit: failed to load d3dcompiler_47.dll");
        m_blitInitFailed = true;
        return false;
    }

    auto pD3DCompile = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(d3dCompiler, "D3DCompile"));
    if (!pD3DCompile) {
        LOG_ERR("OpenXR Blit: GetProcAddress(D3DCompile) failed");
        m_blitInitFailed = true;
        return false;
    }

    static constexpr const char kVsSrc[] =
        "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
        "VSOut main(uint vid : SV_VertexID) {\n"
        "    VSOut o;\n"
        "    float2 p = float2((vid << 1) & 2, vid & 2);\n"
        "    o.uv = float2(p.x, 1.0f - p.y);\n"
        "    o.pos = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);\n"
        "    return o;\n"
        "}\n";

    static constexpr const char kPsSrc[] =
        "Texture2D tex0 : register(t0);\n"
        "SamplerState samp0 : register(s0);\n"
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {\n"
        "    float4 c = tex0.Sample(samp0, uv);\n"
        "    return float4(c.rgb, 1.0f);\n"
        "}\n";

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = pD3DCompile(
        kVsSrc, sizeof(kVsSrc) - 1, "vr_blit_vs.hlsl", nullptr, nullptr,
        "main", "vs_4_0", 0, 0, &vsBlob, &errBlob);
    if (FAILED(hr) || !vsBlob) {
        LOG_ERR("OpenXR Blit: VS compile failed hr=0x%08X", static_cast<unsigned>(hr));
        m_blitInitFailed = true;
        return false;
    }

    errBlob.Reset();
    hr = pD3DCompile(
        kPsSrc, sizeof(kPsSrc) - 1, "vr_blit_ps.hlsl", nullptr, nullptr,
        "main", "ps_4_0", 0, 0, &psBlob, &errBlob);
    if (FAILED(hr) || !psBlob) {
        LOG_ERR("OpenXR Blit: PS compile failed hr=0x%08X", static_cast<unsigned>(hr));
        m_blitInitFailed = true;
        return false;
    }

    hr = m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_blitVs);
    if (FAILED(hr) || !m_blitVs) {
        m_blitInitFailed = true;
        return false;
    }
    hr = m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_blitPs);
    if (FAILED(hr) || !m_blitPs) {
        m_blitInitFailed = true;
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = m_device->CreateSamplerState(&sampDesc, &m_blitSampler);
    if (FAILED(hr) || !m_blitSampler) {
        m_blitInitFailed = true;
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = TRUE;
    hr = m_device->CreateRasterizerState(&rsDesc, &m_blitRasterState);
    if (FAILED(hr) || !m_blitRasterState) {
        m_blitInitFailed = true;
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsDesc{};
    dsDesc.DepthEnable = FALSE;
    dsDesc.StencilEnable = FALSE;
    hr = m_device->CreateDepthStencilState(&dsDesc, &m_blitDepthState);
    if (FAILED(hr) || !m_blitDepthState) {
        m_blitInitFailed = true;
        return false;
    }

    return true;
}

bool OpenXRBridge::BlitBackBufferToTargetLocked(
    ID3D11Texture2D* backBuffer,
    const D3D11_TEXTURE2D_DESC& bbDesc,
    DXGI_FORMAT targetScFormat,
    ID3D11RenderTargetView* rtvDefault,
    ID3D11RenderTargetView* rtvUnorm,
    UINT targetW,
    UINT targetH) {
    if (!backBuffer || !m_device || !m_context || !rtvDefault || targetW == 0 || targetH == 0) {
        return false;
    }
    if (!EnsureBlitResourcesLocked()) {
        return false;
    }

    const DXGI_FORMAT srvFormat = ChooseSrvFormatForBackBuffer(bbDesc.Format, targetScFormat);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> transientSrv;
    ID3D11ShaderResourceView* srcSrv = nullptr;

    const bool needsResolveOrCopy =
        (bbDesc.SampleDesc.Count > 1) ||
        !(bbDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE);
    if (needsResolveOrCopy) {
        const DXGI_FORMAT resolveTexFmt = MakeTypelessFormat(bbDesc.Format);
        const DXGI_FORMAT resolveActionFmt = MapTypelessToConcrete(bbDesc.Format);
        if (!m_resolveTex || !m_resolveSrv ||
            m_resolveWidth != bbDesc.Width ||
            m_resolveHeight != bbDesc.Height ||
            m_resolveFormat != resolveTexFmt) {
            ReleaseBackBufferResolveLocked();
            D3D11_TEXTURE2D_DESC rDesc{};
            rDesc.Width = bbDesc.Width;
            rDesc.Height = bbDesc.Height;
            rDesc.MipLevels = 1;
            rDesc.ArraySize = 1;
            rDesc.Format = resolveTexFmt;
            rDesc.SampleDesc.Count = 1;
            rDesc.SampleDesc.Quality = 0;
            rDesc.Usage = D3D11_USAGE_DEFAULT;
            rDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            HRESULT hrTex = m_device->CreateTexture2D(&rDesc, nullptr, &m_resolveTex);
            if (FAILED(hrTex) || !m_resolveTex) {
                return false;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = srvFormat;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;
            HRESULT hrSrv = m_device->CreateShaderResourceView(m_resolveTex.Get(), &srvDesc, &m_resolveSrv);
            if (FAILED(hrSrv) || !m_resolveSrv) {
                ReleaseBackBufferResolveLocked();
                return false;
            }
            m_resolveWidth = bbDesc.Width;
            m_resolveHeight = bbDesc.Height;
            m_resolveFormat = resolveTexFmt;
        }
        if (bbDesc.SampleDesc.Count > 1) {
            m_context->ResolveSubresource(m_resolveTex.Get(), 0, backBuffer, 0, resolveActionFmt);
        } else {
            m_context->CopyResource(m_resolveTex.Get(), backBuffer);
        }
        srcSrv = m_resolveSrv.Get();
    } else {
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = srvFormat;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;
        HRESULT hrSrv = m_device->CreateShaderResourceView(backBuffer, &srvDesc, &transientSrv);
        if (FAILED(hrSrv) || !transientSrv) {
            hrSrv = m_device->CreateShaderResourceView(backBuffer, nullptr, &transientSrv);
            if (FAILED(hrSrv) || !transientSrv) {
                return false;
            }
        }
        srcSrv = transientSrv.Get();
    }

    ID3D11RenderTargetView* targetRtv =
        ((srvFormat == DXGI_FORMAT_R8G8B8A8_UNORM || srvFormat == DXGI_FORMAT_B8G8R8A8_UNORM) &&
         rtvUnorm)
        ? rtvUnorm
        : rtvDefault;

    // Save minimal D3D11 pipeline state touched by the fullscreen-triangle blit
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> prevRtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> prevDsv;
    m_context->OMGetRenderTargets(1, &prevRtv, &prevDsv);

    UINT numVp = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT prevVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    m_context->RSGetViewports(&numVp, prevVps);

    Microsoft::WRL::ComPtr<ID3D11RasterizerState> prevRs;
    m_context->RSGetState(&prevRs);

    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> prevDss;
    UINT prevStencilRef = 0;
    m_context->OMGetDepthStencilState(&prevDss, &prevStencilRef);

    Microsoft::WRL::ComPtr<ID3D11BlendState> prevBlend;
    FLOAT prevBlendFactor[4]{};
    UINT prevSampleMask = 0xFFFFFFFF;
    m_context->OMGetBlendState(&prevBlend, prevBlendFactor, &prevSampleMask);

    Microsoft::WRL::ComPtr<ID3D11InputLayout> prevInputLayout;
    m_context->IAGetInputLayout(&prevInputLayout);
    D3D11_PRIMITIVE_TOPOLOGY prevTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    m_context->IAGetPrimitiveTopology(&prevTopology);

    Microsoft::WRL::ComPtr<ID3D11VertexShader> prevVs;
    ID3D11ClassInstance* prevVsInst[256]{};
    UINT prevVsInstCount = 256;
    m_context->VSGetShader(&prevVs, prevVsInst, &prevVsInstCount);

    Microsoft::WRL::ComPtr<ID3D11PixelShader> prevPs;
    ID3D11ClassInstance* prevPsInst[256]{};
    UINT prevPsInstCount = 256;
    m_context->PSGetShader(&prevPs, prevPsInst, &prevPsInstCount);

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> prevSrv;
    m_context->PSGetShaderResources(0, 1, &prevSrv);

    Microsoft::WRL::ComPtr<ID3D11SamplerState> prevSamp;
    m_context->PSGetSamplers(0, 1, &prevSamp);

    // Execute fullscreen-triangle blit into targetRtv
    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(targetW);
    vp.Height = static_cast<float>(targetH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    m_context->OMSetRenderTargets(1, &targetRtv, nullptr);
    m_context->RSSetViewports(1, &vp);
    m_context->RSSetState(m_blitRasterState.Get());
    m_context->OMSetDepthStencilState(m_blitDepthState.Get(), 0);
    m_context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    m_context->IASetInputLayout(nullptr);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_context->VSSetShader(m_blitVs.Get(), nullptr, 0);
    m_context->PSSetShader(m_blitPs.Get(), nullptr, 0);
    m_context->PSSetShaderResources(0, 1, &srcSrv);
    m_context->PSSetSamplers(0, 1, m_blitSampler.GetAddressOf());
    m_context->Draw(3, 0);

    // Restore state
    ID3D11ShaderResourceView* nullSrv = nullptr;
    m_context->PSSetShaderResources(0, 1, &nullSrv);
    m_context->PSSetShaderResources(0, 1, prevSrv.GetAddressOf());
    m_context->PSSetSamplers(0, 1, prevSamp.GetAddressOf());
    m_context->VSSetShader(prevVs.Get(), prevVsInst, prevVsInstCount);
    m_context->PSSetShader(prevPs.Get(), prevPsInst, prevPsInstCount);
    for (UINT i = 0; i < prevVsInstCount; ++i) {
        if (prevVsInst[i]) prevVsInst[i]->Release();
    }
    for (UINT i = 0; i < prevPsInstCount; ++i) {
        if (prevPsInst[i]) prevPsInst[i]->Release();
    }
    m_context->IASetInputLayout(prevInputLayout.Get());
    m_context->IASetPrimitiveTopology(prevTopology);
    m_context->OMSetBlendState(prevBlend.Get(), prevBlendFactor, prevSampleMask);
    m_context->OMSetDepthStencilState(prevDss.Get(), prevStencilRef);
    m_context->RSSetState(prevRs.Get());
    if (numVp > 0) {
        m_context->RSSetViewports(numVp, prevVps);
    }
    ID3D11RenderTargetView* prevRtvPtr = prevRtv.Get();
    m_context->OMSetRenderTargets(1, &prevRtvPtr, prevDsv.Get());

    return true;
}

bool OpenXRBridge::BlitBackBufferToEyeLocked(
    ID3D11Texture2D* backBuffer,
    const D3D11_TEXTURE2D_DESC& bbDesc,
    int eyeIndex) {
    if (eyeIndex != 0 && eyeIndex != 1) {
        return false;
    }
    return BlitBackBufferToTargetLocked(
        backBuffer,
        bbDesc,
        m_scFormat,
        m_eyeRtv[eyeIndex].Get(),
        m_eyeRtvUnorm[eyeIndex].Get(),
        m_scWidth,
        m_scHeight);
}

bool OpenXRBridge::EnsureCursorSwapchainLocked() {
    if (m_cursorSwapchain != XR_NULL_HANDLE) {
        return true;
    }
    if (m_session == XR_NULL_HANDLE || !m_device || !m_context || m_maxLayerCount < 2) {
        return false;
    }

    DXGI_FORMAT fmt = ChooseSwapchainFormatLocked(DXGI_FORMAT_R8G8B8A8_UNORM);
    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.format = static_cast<int64_t>(fmt);
    sci.sampleCount = 1;
    sci.width = 32;
    sci.height = 32;
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;

    if (XR_FAILED(CreateSwapchainWithSampledFallback(m_session, sci, &m_cursorSwapchain)) ||
        m_cursorSwapchain == XR_NULL_HANDLE) {
        m_cursorSwapchain = XR_NULL_HANDLE;
        return false;
    }

    uint32_t imgCount = 0;
    if (XR_FAILED(xrEnumerateSwapchainImages(m_cursorSwapchain, 0, &imgCount, nullptr)) || imgCount == 0) {
        DestroyCursorSwapchainLocked();
        return false;
    }
    m_cursorImages.assign(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    if (XR_FAILED(xrEnumerateSwapchainImages(
            m_cursorSwapchain,
            imgCount,
            &imgCount,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(m_cursorImages.data())))) {
        DestroyCursorSwapchainLocked();
        return false;
    }

    // Upload a 32x32 white circle with dark border once
    uint32_t pixels[32 * 32]{};
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            float dx = (static_cast<float>(x) + 0.5f) - 16.0f;
            float dy = (static_cast<float>(y) + 0.5f) - 16.0f;
            float r = std::sqrt(dx * dx + dy * dy);
            if (r <= 10.0f) {
                pixels[y * 32 + x] = 0xFFFFFFFFu; // White core
            } else if (r <= 13.5f) {
                pixels[y * 32 + x] = 0xE0101010u; // Dark outline
            } else {
                pixels[y * 32 + x] = 0x00000000u; // Transparent
            }
        }
    }

    uint32_t idx = 0;
    XrSwapchainImageAcquireInfo acq{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (XR_SUCCEEDED(xrAcquireSwapchainImage(m_cursorSwapchain, &acq, &idx)) && idx < m_cursorImages.size()) {
        XrSwapchainImageWaitInfo waitImg{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        waitImg.timeout = 10000000;
        if (XR_SUCCEEDED(xrWaitSwapchainImage(m_cursorSwapchain, &waitImg))) {
            m_context->UpdateSubresource(m_cursorImages[idx].texture, 0, nullptr, pixels, 32 * 4, 0);
            m_context->Flush();
            m_cursorUploaded = true;
        }
        XrSwapchainImageReleaseInfo rel{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(m_cursorSwapchain, &rel);
    }

    return m_cursorUploaded;
}

bool OpenXRBridge::EnsurePanelSwapchainLocked() {
    if (m_panelSwapchain != XR_NULL_HANDLE) {
        return true;
    }
    if (m_session == XR_NULL_HANDLE || !m_device || !m_context || m_maxLayerCount < 3) {
        return false;
    }

    DXGI_FORMAT fmt = ChooseSwapchainFormatLocked(DXGI_FORMAT_B8G8R8A8_UNORM);
    XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    sci.format = static_cast<int64_t>(fmt);
    sci.sampleCount = 1;
    sci.width = static_cast<uint32_t>(VrSettingsPanel::kWidth);
    sci.height = static_cast<uint32_t>(VrSettingsPanel::kHeight);
    sci.faceCount = 1;
    sci.arraySize = 1;
    sci.mipCount = 1;

    if (XR_FAILED(CreateSwapchainWithSampledFallback(m_session, sci, &m_panelSwapchain)) ||
        m_panelSwapchain == XR_NULL_HANDLE) {
        m_panelSwapchain = XR_NULL_HANDLE;
        return false;
    }

    uint32_t imgCount = 0;
    if (XR_FAILED(xrEnumerateSwapchainImages(m_panelSwapchain, 0, &imgCount, nullptr)) || imgCount == 0) {
        DestroyPanelSwapchainLocked();
        return false;
    }
    m_panelImages.assign(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    if (XR_FAILED(xrEnumerateSwapchainImages(
            m_panelSwapchain,
            imgCount,
            &imgCount,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(m_panelImages.data())))) {
        DestroyPanelSwapchainLocked();
        return false;
    }
    return true;
}

bool OpenXRBridge::EnsureTheaterUiSwapchainsLocked() {
    if (m_session == XR_NULL_HANDLE || !m_device || !m_context || m_maxLayerCount < 4) {
        return false;
    }
    const DXGI_FORMAT fmt = ChooseSwapchainFormatLocked(DXGI_FORMAT_B8G8R8A8_UNORM);

    auto ensureOne = [&](XrSwapchain& sc, std::vector<XrSwapchainImageD3D11KHR>& imgs, uint32_t w, uint32_t h) -> bool {
        if (sc != XR_NULL_HANDLE) {
            return true;
        }
        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.format = static_cast<int64_t>(fmt);
        sci.sampleCount = 1;
        sci.width = w;
        sci.height = h;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;
        if (XR_FAILED(CreateSwapchainWithSampledFallback(m_session, sci, &sc)) || sc == XR_NULL_HANDLE) {
            sc = XR_NULL_HANDLE;
            return false;
        }
        uint32_t count = 0;
        if (XR_FAILED(xrEnumerateSwapchainImages(sc, 0, &count, nullptr)) || count == 0) {
            xrDestroySwapchain(sc);
            sc = XR_NULL_HANDLE;
            return false;
        }
        imgs.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        if (XR_FAILED(xrEnumerateSwapchainImages(
                sc, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data())))) {
            xrDestroySwapchain(sc);
            sc = XR_NULL_HANDLE;
            imgs.clear();
            return false;
        }
        return true;
    };

    const bool okDock = ensureOne(
        m_dockSwapchain, m_dockImages,
        static_cast<uint32_t>(TheaterOverlayUI::kDockWidth),
        static_cast<uint32_t>(TheaterOverlayUI::kDockHeight));
    const bool okKbd = ensureOne(
        m_kbdSwapchain, m_kbdImages,
        static_cast<uint32_t>(TheaterOverlayUI::kKbdWidth),
        static_cast<uint32_t>(TheaterOverlayUI::kKbdHeight));
    return okDock && okKbd;
}

void OpenXRBridge::ResetKeyboardDefaultPoseLocked() {
    // 默认放置在巨幕正下方略偏前处，带 22° 舒适仰角朝向视线（符合 VR 低头打字人体工学）
    const XrPosef hp = GetCurrentHeadPoseLocked();
    const float yaw = ExtractYawFromQuat(hp.orientation);
    const float dist = std::min(1.25f, std::max(0.85f, m_activeTheaterDist - 0.25f));
    m_kbdDragDist = dist;

    const float fwdX = -std::sin(yaw);
    const float fwdZ = -std::cos(yaw);
    m_kbdPose.position = {
        hp.position.x + fwdX * dist,
        hp.position.y - 0.34f * (dist / 1.25f),
        hp.position.z + fwdZ * dist,
    };

    // 绕世界 Y 轴旋转 yaw，再绕局部 X 轴仰角 -22°（-0.384 rad），使键盘正面斜向上对准双目
    constexpr float kTiltRad = -0.384f;
    const float sy = std::sin(0.5f * yaw);
    const float cy = std::cos(0.5f * yaw);
    const float sp = std::sin(0.5f * kTiltRad);
    const float cp = std::cos(0.5f * kTiltRad);
    m_kbdPose.orientation = {cy * sp, sy * cp, -sy * sp, cy * cp};
    m_kbdCustomPlaced = false;
}

XrPosef OpenXRBridge::ComputeKeyboardPoseFromRayLocked(
    const ControllerState& ctrlState,
    const XrPosef& headPose) const {
    Vec3 rR{}, rU{}, rZ{};
    QuatToBasisRowMajor(
        {ctrlState.aimOri[0], ctrlState.aimOri[1], ctrlState.aimOri[2], ctrlState.aimOri[3]},
        rR, rU, rZ);
    const Vec3 rayDir{-rZ.x, -rZ.y, -rZ.z};

    XrPosef out{};
    out.position = {
        ctrlState.aimPos[0] + rayDir.x * m_kbdDragDist,
        ctrlState.aimPos[1] + rayDir.y * m_kbdDragDist,
        ctrlState.aimPos[2] + rayDir.z * m_kbdDragDist,
    };

    // 自由拖动时自动保持水平朝向玩家头部，并叠加 22° 仰角，与 PICO 串流键盘手感一致
    const float toHeadX = headPose.position.x - out.position.x;
    const float toHeadZ = headPose.position.z - out.position.z;
    const float yaw = (toHeadX * toHeadX + toHeadZ * toHeadZ > 1e-4f)
        ? std::atan2(toHeadX, toHeadZ)
        : ExtractYawFromQuat(headPose.orientation);

    constexpr float kTiltRad = -0.384f;
    const float sy = std::sin(0.5f * yaw);
    const float cy = std::cos(0.5f * yaw);
    const float sp = std::sin(0.5f * kTiltRad);
    const float cp = std::cos(0.5f * kTiltRad);
    out.orientation = {cy * sp, sy * cp, -sy * sp, cy * cp};
    return out;
}

bool OpenXRBridge::TogglePanel() {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    bool next = m_panel.ToggleOpen();
    if (next) {
        XrPosef headPose = GetCurrentHeadPoseLocked();
        const VRMode curMode = m_mode.load(std::memory_order_acquire);
        m_panelPose = ComputePanelPoseAhead(
            ComputePanelDistance(curMode, m_activeTheaterDist), headPose, curMode, GetLive6DoF());
        InfantryControls::Instance().ReleaseAll();
    } else {
        InfantryControls::Instance().ArmTriggerReleaseGate();
    }
    LOG_INFO("OpenXR: SettingsPanel -> %s", next ? "OPEN" : "CLOSED");
    return next;
}

void OpenXRBridge::DispatchPanelAction(PanelAction action, const Config& cfg) {
    (void)cfg;
    switch (action) {
    case PanelAction::SwitchToTheater:
        SetModeLocked(VRMode::Theater);
        NotifyManualModeSwitch();
        if (m_panel.IsOpen()) {
            m_panelPose = ComputePanelPoseAhead(
                ComputePanelDistance(VRMode::Theater, m_activeTheaterDist),
                GetCurrentHeadPoseLocked(),
                VRMode::Theater,
                GetLive6DoF());
        }
        break;
    case PanelAction::SwitchToProjection:
        SetModeLocked(VRMode::Projection);
        NotifyManualModeSwitch();
        break;
    case PanelAction::Recenter: {
        m_theaterDistance = GetLiveTheaterDistance();
        m_activeTheaterDist = m_theaterDistance;
        XrPosef headPose{};
        const bool hasPose = TryGetCurrentHeadPoseLocked(headPose);
        UpdateTheaterPoseLocked(m_theaterDistance, headPose);
        const VRMode curMode = m_mode.load(std::memory_order_acquire);
        m_panelPose = ComputePanelPoseAhead(
            ComputePanelDistance(curMode, m_activeTheaterDist), headPose, curMode, GetLive6DoF());
        if (hasPose) {
            m_initialRecenterDone = true;
            m_pendingAutoRecenter = false;
        }
        ResetStereoSubmissionStateLocked();
        break;
    }
    case PanelAction::ToggleAutoSwitch:
        SetLiveAutoSwitchDeploy(!GetLiveAutoSwitchDeploy());
        break;
    case PanelAction::FovScaleDec:
        SetLiveStereoFovDeg(GetLiveStereoFovDeg() - 4.0f);
        break;
    case PanelAction::FovScaleInc:
        SetLiveStereoFovDeg(GetLiveStereoFovDeg() + 4.0f);
        break;
    case PanelAction::IpdDec:
        SetLiveUseDeviceIpd(false);
        SetLiveIpdMeters(GetLiveIpdMeters() - 0.001f, false);
        break;
    case PanelAction::IpdInc:
        SetLiveUseDeviceIpd(false);
        SetLiveIpdMeters(GetLiveIpdMeters() + 0.001f, false);
        break;
    case PanelAction::ToggleDeviceIpd:
        SetLiveUseDeviceIpd(!GetLiveUseDeviceIpd());
        break;
    case PanelAction::ToggleHeadAim:
        SetLiveHeadAim(!GetLiveHeadAim());
        break;
    case PanelAction::ToggleSnapTurn:
        SetLiveSnapTurn(!GetLiveSnapTurn());
        break;
    case PanelAction::TurnSpeedDec:
        if (GetLiveSnapTurn()) {
            SetLiveSnapTurnAngle(GetLiveSnapTurnAngle() - 5.0f);
        } else {
            SetLiveSmoothTurnDeg(GetLiveSmoothTurnDeg() - 15.0f);
        }
        break;
    case PanelAction::TurnSpeedInc:
        if (GetLiveSnapTurn()) {
            SetLiveSnapTurnAngle(GetLiveSnapTurnAngle() + 5.0f);
        } else {
            SetLiveSmoothTurnDeg(GetLiveSmoothTurnDeg() + 15.0f);
        }
        break;
    case PanelAction::Toggle6DoF:
        SetLive6DoF(!GetLive6DoF());
        if (m_panel.IsOpen()) {
            const VRMode curMode = m_mode.load(std::memory_order_acquire);
            m_panelPose = ComputePanelPoseAhead(
                ComputePanelDistance(curMode, m_activeTheaterDist),
                GetCurrentHeadPoseLocked(),
                curMode,
                GetLive6DoF());
        }
        break;
    case PanelAction::ToggleDisableTaa:
        SetLiveDisableTaa(!GetLiveDisableTaa());
        break;
    case PanelAction::ToggleDesktopCloak:
        SetLiveDesktopCloak(!GetLiveDesktopCloak());
        break;
    case PanelAction::ToggleAfrStereo:
        SetLiveAfrStereo(!GetLiveAfrStereo());
        ResetStereoSubmissionStateLocked();
        break;
    case PanelAction::SaveIni:
        SaveLiveConfig();
        break;
    case PanelAction::ClosePanel:
        m_panel.SetOpen(false);
        InfantryControls::Instance().ArmTriggerReleaseGate();
        break;
    default:
        break;
    }
}

void OpenXRBridge::ResetStereoSubmissionStateLocked() {
    m_eyeTexValid[0] = false;
    m_eyeTexValid[1] = false;
    m_sliceSubmitted[0] = false;
    m_sliceSubmitted[1] = false;
    ClearRenderedEyeQueue();
    CameraHook::Instance().ResetAfrParity();
}

void OpenXRBridge::SetModeLocked(VRMode mode) {
    VRMode prev = m_mode.exchange(mode, std::memory_order_release);
    if (mode != prev) {
        ResetStereoSubmissionStateLocked();
    }
    if (mode == VRMode::Theater) {
        InfantryControls::Instance().ReleaseAll();
        m_glideActive = false;
        m_theaterDistance = GetLiveTheaterDistance();
        m_activeTheaterDist = m_theaterDistance;
        UpdateTheaterPoseLocked(m_theaterDistance, GetCurrentHeadPoseLocked());
    } else if (prev == VRMode::Theater && mode == VRMode::Projection) {
        // 退出巨幕进入 3D 沉浸模式时，自动释放所有 switch 快捷键与巨幕鼠标按键，收起拖拽态
        m_theaterUi.ReleaseAllSwitches();
        m_input.ReleaseTheaterMouse();
        m_kbdDragging = false;
        m_theaterUi.SetKeyboardDragging(false);
        InfantryControls::Instance().ArmTriggerReleaseGate();
    }
    if (m_panel.IsOpen() &&
        m_session != XR_NULL_HANDLE && m_viewSpace != XR_NULL_HANDLE && m_localSpace != XR_NULL_HANDLE) {
        m_panelPose = ComputePanelPoseAhead(
            ComputePanelDistance(mode, m_activeTheaterDist),
            GetCurrentHeadPoseLocked(),
            mode,
            GetLive6DoF());
    }
    LOG_INFO("OpenXR: VRMode -> %s", mode == VRMode::Theater ? "Theater" : "Projection");
}

VRMode OpenXRBridge::ToggleModeLocked() {
    VRMode next = (m_mode.load(std::memory_order_acquire) == VRMode::Theater)
        ? VRMode::Projection
        : VRMode::Theater;
    SetModeLocked(next);
    return next;
}

void OpenXRBridge::SetMode(VRMode mode) {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    SetModeLocked(mode);
}

VRMode OpenXRBridge::ToggleMode() {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return m_mode.load(std::memory_order_acquire);
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    return ToggleModeLocked();
}

void OpenXRBridge::NotifyManualModeSwitch() {
    m_deploySm.NotifyManualModeSwitch();
}

void OpenXRBridge::Recenter(float theaterDistance) {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    m_theaterDistance = theaterDistance;
    if (m_session == XR_NULL_HANDLE || m_viewSpace == XR_NULL_HANDLE || m_localSpace == XR_NULL_HANDLE) {
        UpdateTheaterPoseLocked(m_theaterDistance, IdentityPose());
        return;
    }

    XrPosef headPose{};
    const bool hasPose = TryGetCurrentHeadPoseLocked(headPose);
    m_activeTheaterDist = m_theaterDistance;
    UpdateTheaterPoseLocked(m_theaterDistance, headPose);
    const VRMode curMode = m_mode.load(std::memory_order_acquire);
    m_panelPose = ComputePanelPoseAhead(
        ComputePanelDistance(curMode, m_activeTheaterDist), headPose, curMode, GetLive6DoF());
    if (hasPose) {
        m_initialRecenterDone = true;
        m_pendingAutoRecenter = false;
    }
    ResetStereoSubmissionStateLocked();
    LOG_INFO("OpenXR: Recentered Theater+Panel+Stereo origin at dist=%.2fm (pos=%.2f,%.2f,%.2f)",
             m_theaterDistance,
             m_theaterPose.position.x,
             m_theaterPose.position.y,
             m_theaterPose.position.z);
}

void OpenXRBridge::OnBeforeResize() {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    ReleaseBackBufferResolveLocked();
}

bool OpenXRBridge::OnPresent(IDXGISwapChain* swapChain, const Config& cfg) {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC scDesc{};
    Microsoft::WRL::ComPtr<ID3D11Device> scDevice;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
    D3D11_TEXTURE2D_DESC bbDesc{};
    bool canBlitBackBuffer = (swapChain != nullptr);

    if (swapChain) {
        if (FAILED(swapChain->GetDesc(&scDesc))) {
            return false;
        }
        HRESULT hr = swapChain->GetDevice(IID_PPV_ARGS(&scDevice));
        if (FAILED(hr) || !scDevice) {
            return false;
        }
        HRESULT removedReason = scDevice->GetDeviceRemovedReason();
        if (removedReason != S_OK) {
            Logger::Instance().LogRateLimited(
                LogLevel::Error, m_lastDevRemovedLogMs, 5000,
                "D3D11 DeviceRemovedReason=0x%08X; skipping OpenXR submission",
                static_cast<unsigned>(removedReason));
            return false;
        }
        if (scDesc.BufferDesc.Width < 320 || scDesc.BufferDesc.Height < 240) {
            canBlitBackBuffer = false;
        }
        if (scDesc.OutputWindow && !IsWindowVisible(scDesc.OutputWindow)) {
            canBlitBackBuffer = false;
        }
        if (canBlitBackBuffer) {
            hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
            if (FAILED(hr) || !backBuffer) {
                canBlitBackBuffer = false;
            } else {
                backBuffer->GetDesc(&bbDesc);
                if (bbDesc.Width < 320 || bbDesc.Height < 240) {
                    canBlitBackBuffer = false;
                }
            }
        }
    }

    std::unique_lock<std::mutex> lock(m_xrMutex);
    PollEventsLocked();

    if (!m_initialized.load(std::memory_order_acquire) ||
        !m_sessionRunning.load(std::memory_order_acquire)) {
        return false;
    }

    if (!scDevice) {
        if (!m_device || !m_context) {
            return false;
        }
        if (m_device->GetDeviceRemovedReason() != S_OK) {
            return false;
        }
        scDevice = m_device;
    }

    if (!canBlitBackBuffer) {
        backBuffer.Reset();
        bbDesc.Format = (scDesc.BufferDesc.Format != DXGI_FORMAT_UNKNOWN)
            ? scDesc.BufferDesc.Format
            : ((m_bbFormat != DXGI_FORMAT_UNKNOWN) ? m_bbFormat : DXGI_FORMAT_R8G8B8A8_UNORM);
        bbDesc.SampleDesc.Count = 1;
    }

    if (m_device.Get() != scDevice.Get()) {
        DestroyTheaterUiSwapchainsLocked();
        DestroyPanelSwapchainLocked();
        DestroyCursorSwapchainLocked();
        DestroyTheaterSwapchainLocked();
        DestroySwapchainLocked();
        DestroyBlitResourcesLocked();
        m_device = scDevice;
        m_device->GetImmediateContext(&m_context);
        if (!m_context) {
            m_device.Reset();
            return false;
        }
    }

    if (canBlitBackBuffer) {
        m_lastBbWidth = bbDesc.Width;
        m_lastBbHeight = bbDesc.Height;
    } else if (m_lastBbWidth == 0 || m_lastBbHeight == 0) {
        if (scDesc.BufferDesc.Width >= 320 && scDesc.BufferDesc.Height >= 240) {
            m_lastBbWidth = scDesc.BufferDesc.Width;
            m_lastBbHeight = scDesc.BufferDesc.Height;
        }
    }

    VRMode mode = m_mode.load(std::memory_order_acquire);
    const float quadAspect = (m_lastBbWidth > 0 && m_lastBbHeight > 0)
        ? (static_cast<float>(m_lastBbWidth) / static_cast<float>(m_lastBbHeight))
        : (16.0f / 9.0f);
    const float baseTheaterWidth = cfg.theaterWidth;
    const float baseQuadH = baseTheaterWidth / quadAspect;
    float quadW = baseTheaterWidth;
    float quadH = baseQuadH;

    LARGE_INTEGER inputFreq{}, nowInputQpc{};
    QueryPerformanceFrequency(&inputFreq);
    QueryPerformanceCounter(&nowInputQpc);
    float dtSec = static_cast<float>(QpcDeltaMs(m_lastInputQpc, nowInputQpc, inputFreq) * 0.001);
    if (dtSec < 0.0f || dtSec > 0.1f) {
        dtSec = 0.016f;
    }
    m_lastInputQpc = nowInputQpc;
    // 每帧推进左侧快捷键/虚拟键盘的 85ms 点按保持队列，切模式也不卡键
    m_theaterUi.UpdateTimedTaps(dtSec);

    m_sessionRunningElapsedSec += dtSec;
    if (m_sessionRunningElapsedSec > 10.0f) {
        m_seatedUniverseSettled = true;
    }

    XrPosef trackedHp{};
    const bool hasValidHeadPose = TryGetCurrentHeadPoseLocked(trackedHp);
    if (hasValidHeadPose) {
        // Initial auto-recenter at eye height ONLY when a valid HMD pose is available (never IdentityPose)
        if (!m_initialRecenterDone &&
            (m_sessionState == XR_SESSION_STATE_FOCUSED || m_sessionState == XR_SESSION_STATE_VISIBLE)) {
            m_theaterDistance = GetLiveTheaterDistance();
            m_activeTheaterDist = m_theaterDistance;
            UpdateTheaterPoseLocked(m_theaterDistance, trackedHp);
            m_panelPose = ComputePanelPoseAhead(
                ComputePanelDistance(mode, m_activeTheaterDist), trackedHp, mode, GetLive6DoF());
            m_initialRecenterDone = true;
            m_pendingAutoRecenter = false;
        } else if (m_initialRecenterDone) {
            bool startupSeatedJump = false;
            if (!m_seatedUniverseSettled &&
                m_sessionRunningElapsedSec <= 10.0f &&
                m_hasPrevTrackedHeadPos) {
                const float jdx = trackedHp.position.x - m_prevTrackedHeadPos.x;
                const float jdy = trackedHp.position.y - m_prevTrackedHeadPos.y;
                const float jdz = trackedHp.position.z - m_prevTrackedHeadPos.z;
                const float jDistSq = jdx * jdx + jdy * jdy + jdz * jdz;
                if (std::fabs(jdy) > 0.65f || jDistSq > (0.80f * 0.80f)) {
                    startupSeatedJump = true;
                }
            }
            if (m_pendingAutoRecenter || startupSeatedJump) {
                if (startupSeatedJump) {
                    m_seatedUniverseSettled = true;
                }
                m_pendingAutoRecenter = false;
                m_theaterDistance = GetLiveTheaterDistance();
                if (!m_glideActive) {
                    m_activeTheaterDist = m_theaterDistance;
                    UpdateTheaterPoseLocked(m_theaterDistance, trackedHp);
                } else {
                    m_recenterPos = {trackedHp.position.x, trackedHp.position.y, trackedHp.position.z};
                    m_recenterYaw = ExtractYawFromQuat(trackedHp.orientation);
                    m_theaterPose = ComputeQuadPoseAheadLocked(m_activeTheaterDist, trackedHp);
                }
                if (m_panel.IsOpen()) {
                    m_panelPose = ComputePanelPoseAhead(
                        ComputePanelDistance(mode, m_activeTheaterDist), trackedHp, mode, GetLive6DoF());
                }
                LOG_INFO("OpenXR: auto-recentered Theater+Panel after reference space jump");
            }
        }
        m_prevTrackedHeadPos = trackedHp.position;
        m_hasPrevTrackedHeadPos = true;
    }

    // Auto-sync SteamVR hardware IPD if UseDeviceIPD=1
    if (GetLiveUseDeviceIpd() && m_readyViewsValid) {
        const float dx = m_readyViews[1].pose.position.x - m_readyViews[0].pose.position.x;
        const float dy = m_readyViews[1].pose.position.y - m_readyViews[0].pose.position.y;
        const float dz = m_readyViews[1].pose.position.z - m_readyViews[0].pose.position.z;
        const float hwIpd = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (hwIpd >= 0.050f && hwIpd <= 0.080f && std::fabs(hwIpd - GetLiveIpdMeters()) > 0.0003f) {
            SetLiveIpdMeters(hwIpd, true);
        }
    }

    ControllerState ctrlState = m_input.PollControllerState(
        m_localSpace, m_readyDisplayTime, m_sessionRunning.load(std::memory_order_acquire));

    bool hasForeground = (scDesc.OutputWindow == nullptr) || (GetForegroundWindow() == scDesc.OutputWindow);
    if (!hasForeground &&
        scDesc.OutputWindow != nullptr &&
        m_sessionState == XR_SESSION_STATE_FOCUSED &&
        ctrlState.controllersActive) {
        uint64_t nowMs = Logger::NowMs();
        if (nowMs - m_lastFgAttemptMs >= 1000) {
            m_lastFgAttemptMs = nowMs;
            SetForegroundWindow(scDesc.OutputWindow);
            hasForeground = (GetForegroundWindow() == scDesc.OutputWindow);
        }
    }

    // Smooth Theater glide animation (deploy zoom-in / death pull-out)
    if (m_glideActive) {
        m_glideElapsed += dtSec;
        const float rawT = std::min(1.0f, m_glideElapsed / std::max(0.05f, m_glideDuration));
        const float easeT = m_glideToProjection
            ? (rawT * rawT * (3.0f - 2.0f * rawT))
            : (1.0f - (1.0f - rawT) * (1.0f - rawT) * (1.0f - rawT));
        const float dist = m_glideStartDist + (m_glideEndDist - m_glideStartDist) * easeT;
        m_activeTheaterDist = dist;
        if (m_glideToProjection) {
            const float expandScale = 1.0f + 0.15f * easeT;
            quadW = baseTheaterWidth * expandScale;
            quadH = quadW / quadAspect;
        }
        XrPosef glideHp{};
        if (!TryGetCurrentHeadPoseLocked(glideHp)) {
            const float halfYaw = 0.5f * m_recenterYaw;
            glideHp.orientation = {0.0f, std::sin(halfYaw), 0.0f, std::cos(halfYaw)};
            glideHp.position = {m_recenterPos.x, m_recenterPos.y, m_recenterPos.z};
        }
        UpdateTheaterPoseLocked(dist, glideHp);
        if (rawT >= 1.0f) {
            m_glideActive = false;
            m_activeTheaterDist = GetLiveTheaterDistance();
            if (m_glideToProjection) {
                UpdateTheaterPoseLocked(m_activeTheaterDist, glideHp);
                SetModeLocked(VRMode::Projection);
                mode = VRMode::Projection;
            }
        }
    }

    // Stage A: 基于 ClientPlayer 真实状态指针自动切换巨幕 / 第一人称沉浸模式
    // （全地图、坦克/飞机/战马含第三人称通用；若偏移未验证则自动降级到旧相机启发式）
    if (cfg.autoSwitchDeployMode && CameraMonitor::Instance().IsBuildSupported()) {
        bool camValid = false;
        float camFar = 0.0f;
        float camFovYDeg = 0.0f;
        float camPitchDeg = 0.0f;
        Vec3 camPos{};

        UnpatchedCameraState ucam{};
        if (CameraHook::Instance().GetUnpatchedMainCamera(ucam) && ucam.valid) {
            camValid = true;
            camFar = ucam.farPlane;
            camFovYDeg = ucam.fovYDeg;
            camPitchDeg = ucam.pitchDeg;
            camPos = ucam.pos;
        } else {
            CameraSnapshot snap = CameraMonitor::Instance().ReadCameraSnapshot();
            camValid = snap.valid;
            camFar = snap.farPlane;
            camFovYDeg = snap.fovYDeg;
            camPitchDeg = snap.pitchDeg;
            camPos = snap.pos;
        }

        DeployModeAction act = DeployModeAction::None;
        DeployTransitionReason reason = DeployTransitionReason::None;
        PlayerRealState realState{};
        if (CameraHook::Instance().IsPlayerStateSupported() &&
            CameraHook::Instance().GetLatestPlayerState(realState)) {
            act = m_deploySm.UpdateFromPlayerState(true, realState, camValid, camPos, dtSec, reason);
        } else {
            const bool isHoldingAds = (ctrlState.leftTrigger > 0.30f);
            act = m_deploySm.Update(
                true, camValid, camFar, camFovYDeg, camPitchDeg, camPos, isHoldingAds, dtSec);
            reason = (act == DeployModeAction::SwitchToProjection)
                ? DeployTransitionReason::Deploy
                : DeployTransitionReason::DeathOrMenu;
        }

        const float transDurSec = std::max(0.08f, static_cast<float>(cfg.transitionDurationMs) * 0.001f);
        if (act == DeployModeAction::SwitchToTheater &&
            (mode != VRMode::Theater || (m_glideActive && m_glideToProjection))) {
            SetModeLocked(VRMode::Theater);
            mode = VRMode::Theater;
            if (cfg.smoothDeathTransition) {
                m_glideActive = true;
                m_glideToProjection = false;
                m_glideElapsed = 0.0f;
                m_glideDuration = transDurSec;
                m_glideStartDist = 0.45f;
                m_glideEndDist = GetLiveTheaterDistance();
                m_activeTheaterDist = m_glideStartDist;
                XrPosef hp{};
                if (!TryGetCurrentHeadPoseLocked(hp)) {
                    const float halfYaw = 0.5f * m_recenterYaw;
                    hp.orientation = {0.0f, std::sin(halfYaw), 0.0f, std::cos(halfYaw)};
                    hp.position = {m_recenterPos.x, m_recenterPos.y, m_recenterPos.z};
                }
                UpdateTheaterPoseLocked(m_activeTheaterDist, hp);
            } else {
                m_glideActive = false;
            }
        } else if (act == DeployModeAction::SwitchToProjection &&
                   mode != VRMode::Projection &&
                   !(m_glideActive && m_glideToProjection)) {
            const bool useSmooth = (reason == DeployTransitionReason::Revive)
                ? cfg.smoothReviveTransition
                : cfg.smoothDeployTransition;
            if (useSmooth) {
                m_glideActive = true;
                m_glideToProjection = true;
                m_glideElapsed = 0.0f;
                m_glideDuration = transDurSec;
                m_glideStartDist = GetLiveTheaterDistance();
                m_glideEndDist = 0.45f;
                m_activeTheaterDist = m_glideStartDist;
            } else {
                m_glideActive = false;
                SetModeLocked(VRMode::Projection);
                mode = VRMode::Projection;
            }
        }
    }

    const bool allowShortcuts =
        (m_sessionState == XR_SESSION_STATE_FOCUSED || m_sessionState == XR_SESSION_STATE_VISIBLE);
    const bool allowGameplaySendInput =
        (m_sessionState == XR_SESSION_STATE_FOCUSED) && hasForeground;

    // Stage B v2: 双模式严格分离——仅在「6DoF 自由控枪模式 (!HeadAim)」且步兵 3D 模式下启用 6DoF 控枪与真实弹道；
    // 切回「头瞄模式 (HeadAim=ON)」时立即重置并透传原版 Stage A 瞄准与弹道
    PlayerRealState curPlayerState{};
    const bool hasCurPlayerState = CameraHook::Instance().GetLatestPlayerState(curPlayerState);
    const bool onFoot6DoFActive =
        !GetLiveHeadAim() &&
        cfg.enable6DoFWeapon &&
        (mode == VRMode::Projection) &&
        !m_panel.IsOpen() &&
        allowGameplaySendInput &&
        (!hasCurPlayerState || curPlayerState.lifeState == PlayerLifeState::AliveInfantry);
    if (onFoot6DoFActive && hasValidHeadPose) {
        const Quat hmdQ{trackedHp.orientation.x, trackedHp.orientation.y, trackedHp.orientation.z, trackedHp.orientation.w};
        const Vec3 hmdP{trackedHp.position.x, trackedHp.position.y, trackedHp.position.z};
        const WeaponVrPose wp = m_weaponSolver.Update(hmdQ, hmdP, ctrlState, cfg, dtSec);
        InfantryControls::Instance().SetTwoHandGripSuppress(wp.nearForegrip || wp.twoHandActive);

        Mat4 eyeWorld{};
        if (CameraHook::Instance().GetLatestPatchedEyeTransform(eyeWorld)) {
            WeaponVrHook::Instance().PublishFrameContext(
                wp,
                eyeWorld,
                CameraHook::Instance().GetLatestLocalPlayerPtr(),
                true,
                cfg);
        }

        // Stage B v3.3: 将双控制器位姿统一旋转到 -m_recenterYaw 对齐的士兵局部空间（与 ComposeEyeTransform 完全一致），
        // 彻底消除右摇杆转向或回正后 3D 手部/枪械/火光留在原坐标的漂移问题！
        const float invRecenterHalf = -0.5f * m_recenterYaw;
        const Quat qInvRecenter{0.0f, std::sin(invRecenterHalf), 0.0f, std::cos(invRecenterHalf)};

        SkeletonIkHandState ikState{};
        ikState.active = true;
        ikState.twoHandActive = wp.twoHandActive;
        ikState.use6DoF = cfg.enable6DoFTranslation;
        ikState.headPos = {0.0f, 0.0f, 0.0f};
        ikState.headOri = QuatNormalize(QuatMultiply(qInvRecenter, hmdQ));
        StereoHeadSample curHead{};
        if (GetLatestHeadSample(curHead) && curHead.valid) {
            ikState.eyePosOffset = curHead.eyePos[0];
        }
        UnpatchedCameraState unpatchedCam{};
        if (CameraHook::Instance().GetUnpatchedMainCamera(unpatchedCam) && unpatchedCam.valid) {
            ikState.gamePitchRad = unpatchedCam.pitchDeg * 0.017453292519943295f;
        }
        ikState.leftValid = ctrlState.leftGripPoseValid || ctrlState.leftAimPoseValid;
        if (ikState.leftValid) {
            const Vec3 rawLPos = ctrlState.leftGripPoseValid
                ? Vec3{ctrlState.leftGripPos[0], ctrlState.leftGripPos[1], ctrlState.leftGripPos[2]}
                : Vec3{ctrlState.leftAimPos[0], ctrlState.leftAimPos[1], ctrlState.leftAimPos[2]};
            const Quat rawLOri = ctrlState.leftAimPoseValid
                ? Quat{ctrlState.leftAimOri[0], ctrlState.leftAimOri[1], ctrlState.leftAimOri[2], ctrlState.leftAimOri[3]}
                : Quat{ctrlState.leftGripOri[0], ctrlState.leftGripOri[1], ctrlState.leftGripOri[2], ctrlState.leftGripOri[3]};
            ikState.leftPos = QuatRotateVec(qInvRecenter, {rawLPos.x - hmdP.x, rawLPos.y - hmdP.y, rawLPos.z - hmdP.z});
            ikState.leftOri = QuatNormalize(QuatMultiply(qInvRecenter, rawLOri));
        }
        ikState.rightValid = ctrlState.rightGripPoseValid || ctrlState.aimPoseValid;
        if (ikState.rightValid) {
            const Vec3 rawRPos = ctrlState.rightGripPoseValid
                ? Vec3{ctrlState.rightGripPos[0], ctrlState.rightGripPos[1], ctrlState.rightGripPos[2]}
                : Vec3{ctrlState.aimPos[0], ctrlState.aimPos[1], ctrlState.aimPos[2]};
            const Quat rawROri = ctrlState.aimPoseValid
                ? Quat{ctrlState.aimOri[0], ctrlState.aimOri[1], ctrlState.aimOri[2], ctrlState.aimOri[3]}
                : Quat{ctrlState.rightGripOri[0], ctrlState.rightGripOri[1], ctrlState.rightGripOri[2], ctrlState.rightGripOri[3]};
            ikState.rightPos = QuatRotateVec(qInvRecenter, {rawRPos.x - hmdP.x, rawRPos.y - hmdP.y, rawRPos.z - hmdP.z});
            ikState.rightOri = QuatNormalize(QuatMultiply(qInvRecenter, rawROri));
        }
        if (wp.valid && wp.twoHandActive) {
            ikState.hasTwoHandDir = true;
            ikState.twoHandFwdLocal = QuatRotateVec(qInvRecenter, QuatRotateVec(hmdQ, wp.relForward));
            ikState.twoHandUpLocal = QuatRotateVec(qInvRecenter, QuatRotateVec(hmdQ, wp.relUp));
        }
        // OpenXR aimPose 本身已沿枪管前向（0° 偏置），仅在回退到 gripPose 时才叠加 WeaponPitchOffsetDeg，避免压低枪口受限
        ikState.weaponPitchOffsetDeg = ctrlState.aimPoseValid ? 0.0f : cfg.weaponPitchOffsetDeg;
        ikState.muzzleForwardOffset = cfg.muzzleForwardOffset;
        SkeletonIkHook::Instance().PublishHandState(ikState);

        // 将 1P 骨架 IK 实际求解的 Wep_Root 枪口与未改写主相机矩阵同步给 WeaponVrHook，消除弹道偏右与火光错位
        SolvedWeaponCamPose solvedWep{};
        Mat4 unpatchedCamWorld{};
        if (SkeletonIkHook::Instance().GetSolvedWeaponCamPose(solvedWep) &&
            solvedWep.valid &&
            CameraHook::Instance().GetLatestUnpatchedMainTransform(unpatchedCamWorld)) {
            WeaponVrHook::Instance().PublishExactBarrelPose(
                true,
                unpatchedCamWorld,
                solvedWep.wepPosInCam,
                solvedWep.muzzlePosInCam,
                solvedWep.barrelFwdInCam,
                solvedWep.barrelUpInCam);
        } else {
            WeaponVrHook::Instance().PublishExactBarrelPose(false, Mat4{}, {}, {}, {}, {});
        }
    } else {
        m_weaponSolver.Reset();
        InfantryControls::Instance().SetTwoHandGripSuppress(false);
        WeaponVrHook::Instance().PublishFrameContext(WeaponVrPose{}, Mat4{}, 0, false, cfg);
        SkeletonIkHook::Instance().PublishHandState(SkeletonIkHandState{});
    }

    ShortcutEvents shortcuts = InfantryControls::Instance().Update(
        ctrlState,
        cfg,
        dtSec,
        (mode == VRMode::Projection) && allowGameplaySendInput,
        allowShortcuts,
        true,
        m_panel.IsOpen());

    if (shortcuts.headAimTurnRad != 0.0f) {
        CameraHook::Instance().StepHeadAimAnchor(shortcuts.headAimTurnRad);
    }
    if (shortcuts.togglePanel) {
        bool opened = m_panel.ToggleOpen();
        if (opened) {
            m_panelPose = ComputePanelPoseAhead(
                ComputePanelDistance(mode, m_activeTheaterDist),
                GetCurrentHeadPoseLocked(),
                mode,
                GetLive6DoF());
            InfantryControls::Instance().ReleaseAll();
            m_theaterUi.ReleaseAllSwitches();
            m_input.ReleaseTheaterMouse();
            m_kbdDragging = false;
            m_theaterUi.SetKeyboardDragging(false);
        } else {
            InfantryControls::Instance().ArmTriggerReleaseGate();
        }
        LOG_INFO("OpenXR: SettingsPanel -> %s (controller)", opened ? "OPEN" : "CLOSED");
    }
    if (shortcuts.toggleMode) {
        mode = ToggleModeLocked();
        NotifyManualModeSwitch();
    }
    if (shortcuts.recenter) {
        m_theaterDistance = GetLiveTheaterDistance();
        m_activeTheaterDist = m_theaterDistance;
        XrPosef hp{};
        const bool hasPose = TryGetCurrentHeadPoseLocked(hp);
        UpdateTheaterPoseLocked(m_theaterDistance, hp);
        m_panelPose = ComputePanelPoseAhead(
            ComputePanelDistance(mode, m_activeTheaterDist), hp, mode, GetLive6DoF());
        m_kbdCustomPlaced = false;
        if (hasPose) {
            m_initialRecenterDone = true;
            m_pendingAutoRecenter = false;
        }
        ResetStereoSubmissionStateLocked();
    }

    TheaterCursorState panelCursor{};
    if (m_panel.IsOpen()) {
        float pu = 0.0f, pv = 0.0f;
        ControllerState panelRayState = ctrlState;
        if (!panelRayState.aimPoseValid) {
            XrPosef hp = GetCurrentHeadPoseLocked();
            panelRayState.aimPoseValid = true;
            panelRayState.aimPos[0] = hp.position.x;
            panelRayState.aimPos[1] = hp.position.y;
            panelRayState.aimPos[2] = hp.position.z;
            panelRayState.aimOri[0] = hp.orientation.x;
            panelRayState.aimOri[1] = hp.orientation.y;
            panelRayState.aimOri[2] = hp.orientation.z;
            panelRayState.aimOri[3] = hp.orientation.w;
        }
        bool hitPanel = XrInput::RaycastControllerQuad(panelRayState, m_panelPose, kPanelQuadWidth, kPanelQuadHeight, pu, pv);
        m_panel.SetHoverUV(hitPanel, pu, pv);
        if (hitPanel) {
            panelCursor.visible = true;
            panelCursor.u = pu;
            panelCursor.v = pv;
            bool trigDown = (ctrlState.rightTrigger > 0.55f);
            PanelAction sliderAct = PanelAction::None;
            float norm01 = 0.0f;
            if (trigDown && m_panel.HitTestSliderUV(pu, pv, sliderAct, norm01)) {
                if (sliderAct == PanelAction::FovSlider) {
                    SetLiveStereoFovDeg(60.0f + norm01 * 120.0f);
                } else if (sliderAct == PanelAction::ProjScaleSlider) {
                    SetLiveProjectionFovScale(0.60f + norm01 * 0.40f);
                } else if (sliderAct == PanelAction::IpdSlider) {
                    SetLiveUseDeviceIpd(false);
                    SetLiveIpdMeters(0.020f + norm01 * 0.100f, false);
                } else if (sliderAct == PanelAction::TurnSpeedSlider) {
                    if (GetLiveSnapTurn()) {
                        SetLiveSnapTurnAngle(10.0f + norm01 * 80.0f);
                    } else {
                        SetLiveSmoothTurnDeg(15.0f + norm01 * 345.0f);
                    }
                } else if (sliderAct == PanelAction::HudSafeAreaSlider) {
                    SetLiveHudSafeArea(0.50f + norm01 * 0.50f);
                } else if (sliderAct == PanelAction::TheaterDistSlider) {
                    float dist = 0.80f + norm01 * 2.70f;
                    SetLiveTheaterDistance(dist);
                    m_theaterDistance = GetLiveTheaterDistance();
                    if (!m_glideActive) {
                        m_activeTheaterDist = m_theaterDistance;
                        XrPosef anchor{};
                        float halfYaw = 0.5f * m_recenterYaw;
                        anchor.orientation = {0.0f, std::sin(halfYaw), 0.0f, std::cos(halfYaw)};
                        anchor.position = {m_recenterPos.x, m_recenterPos.y, m_recenterPos.z};
                        UpdateTheaterPoseLocked(m_theaterDistance, anchor);
                        if (mode == VRMode::Theater) {
                            m_panelPose = ComputePanelPoseAhead(
                                ComputePanelDistance(mode, m_activeTheaterDist),
                                GetCurrentHeadPoseLocked(),
                                mode,
                                GetLive6DoF());
                        }
                    }
                }
            } else if (trigDown && !m_prevPanelTrigger) {
                PanelAction act = m_panel.HitTestUV(pu, pv);
                if (act != PanelAction::None) {
                    DispatchPanelAction(act, cfg);
                }
            }
            m_prevPanelTrigger = trigDown;
        } else {
            m_prevPanelTrigger = false;
        }

        PanelViewState pvState{};
        pvState.isProjection = (m_mode.load(std::memory_order_acquire) == VRMode::Projection);
        pvState.autoSwitchDeploy = GetLiveAutoSwitchDeploy();
        pvState.stereoFovDeg = GetLiveStereoFovDeg();
        pvState.projectionFovScale = GetLiveProjectionFovScale();
        pvState.ipdMeters = GetLiveIpdMeters();
        pvState.useDeviceIpd = GetLiveUseDeviceIpd();
        pvState.enableHeadAim = GetLiveHeadAim();
        pvState.snapTurn = GetLiveSnapTurn();
        pvState.snapTurnAngleDeg = GetLiveSnapTurnAngle();
        pvState.smoothTurnDegPerSec = GetLiveSmoothTurnDeg();
        pvState.enable6DoF = GetLive6DoF();
        pvState.disableTaa = GetLiveDisableTaa();
        pvState.desktopCloaked = GetLiveDesktopCloak();
        pvState.afrStereo = GetLiveAfrStereo();
        pvState.hudSafeArea = GetLiveHudSafeArea();
        pvState.theaterDistance = GetLiveTheaterDistance();
        m_panel.SetState(pvState);
        if (m_panel.RenderIfDirty() && EnsurePanelSwapchainLocked()) {
            uint32_t pIdx = 0;
            XrSwapchainImageAcquireInfo pacq{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            if (XR_SUCCEEDED(xrAcquireSwapchainImage(m_panelSwapchain, &pacq, &pIdx)) && pIdx < m_panelImages.size()) {
                XrSwapchainImageWaitInfo pwait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                pwait.timeout = 4000000;
                if (XR_SUCCEEDED(xrWaitSwapchainImage(m_panelSwapchain, &pwait))) {
                    m_context->UpdateSubresource(
                        m_panelImages[pIdx].texture, 0, nullptr,
                        m_panel.GetPixelsBGRA(), VrSettingsPanel::kWidth * 4, 0);
                    m_context->Flush();
                }
                XrSwapchainImageReleaseInfo prel{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(m_panelSwapchain, &prel);
            }
        }
    } else {
        m_prevPanelTrigger = false;
    }

    CameraHook::Instance().SetPanelOpen(m_panel.IsOpen());

    // 计算左侧独立圆形快捷键列与可拖拽虚拟键盘的空间姿态与安全物理尺寸（严守 LOD <= 0 防黑边）
    const float activeDist = std::max(0.80f, m_activeTheaterDist);
    const float dockScale = activeDist / 2.50f;
    const float dockW = 0.34f * dockScale;
    const float dockH = 1.68f * dockScale;
    {
        Vec3 qR{}, qU{}, qN{};
        QuatToBasisRowMajor(
            {m_theaterPose.orientation.x,
             m_theaterPose.orientation.y,
             m_theaterPose.orientation.z,
             m_theaterPose.orientation.w},
            qR, qU, qN);
        const float leftOffset = -0.5f * quadW - 0.5f * dockW - 0.06f * dockScale;
        const float fwdOffset = 0.025f * dockScale;
        m_dockPose.orientation = m_theaterPose.orientation;
        m_dockPose.position = {
            m_theaterPose.position.x + qR.x * leftOffset + qN.x * fwdOffset,
            m_theaterPose.position.y + qR.y * leftOffset + qN.y * fwdOffset,
            m_theaterPose.position.z + qR.z * leftOffset + qN.z * fwdOffset,
        };
    }

    if (m_theaterUi.IsKeyboardOpen() && !m_kbdCustomPlaced && !m_kbdDragging) {
        ResetKeyboardDefaultPoseLocked();
    }
    const XrPosef curHeadPose = GetCurrentHeadPoseLocked();
    const float kbdDx = m_kbdPose.position.x - curHeadPose.position.x;
    const float kbdDy = m_kbdPose.position.y - curHeadPose.position.y;
    const float kbdDz = m_kbdPose.position.z - curHeadPose.position.z;
    const float kbdDistToHead = std::max(0.65f, std::sqrt(kbdDx * kbdDx + kbdDy * kbdDy + kbdDz * kbdDz));
    const float kbdScale = std::max(0.85f, kbdDistToHead / 1.25f);
    const float kbdW = 0.88f * kbdScale;
    const float kbdH = 0.36f * kbdScale;

    enum class TheaterCursorSurface : uint8_t {
        None = 0,
        TheaterQuad,
        ShortcutDock,
        VirtualKeyboard,
    };
    TheaterCursorSurface activeCursorSurface = TheaterCursorSurface::None;
    TheaterCursorState cursorState{};

    if (mode == VRMode::Theater && !m_panel.IsOpen()) {
        if (!allowGameplaySendInput) {
            // 窗口失焦或头显失去输入焦点时自动释放 switch 保持键与鼠标拖拽，防止卡键
            m_theaterUi.ReleaseAllSwitches();
            m_input.ReleaseTheaterMouse();
            m_kbdDragging = false;
            m_theaterUi.SetKeyboardDragging(false);
        }

        const bool trigDown = (ctrlState.rightTrigger > 0.55f);
        const bool gripDown = (ctrlState.rightGrip > 0.65f);
        bool uiConsumedRay = false;

        // 1. 优先处理正在进行的 PICO 风格 3D 键盘自由拖动
        if (m_theaterUi.IsKeyboardOpen() && m_kbdDragging) {
            const bool keepDrag = m_kbdDragByGrip ? gripDown : trigDown;
            if (keepDrag && ctrlState.aimPoseValid) {
                // 拖动期间支持右手摇杆推拉键盘远近（0.65m .. 2.80m）
                if (std::fabs(ctrlState.rightStickY) > cfg.stickDeadzone) {
                    const float norm = (std::fabs(ctrlState.rightStickY) - cfg.stickDeadzone)
                        / std::max(0.05f, 1.0f - cfg.stickDeadzone);
                    const float dir = (ctrlState.rightStickY > 0.0f) ? 1.0f : -1.0f;
                    m_kbdDragDist = std::max(0.65f, std::min(2.80f, m_kbdDragDist + dir * norm * 1.10f * dtSec));
                }
                m_kbdPose = ComputeKeyboardPoseFromRayLocked(ctrlState, curHeadPose);
                m_kbdCustomPlaced = true;
                uiConsumedRay = true;
                m_theaterUi.SetKeyboardHoverUV(false, 0.0f, 0.0f);
                m_theaterUi.SetDockHoverUV(false, 0.0f, 0.0f);
                m_input.ReleaseTheaterMouse();
            } else {
                m_kbdDragging = false;
                m_theaterUi.SetKeyboardDragging(false);
            }
        }

        // 2. 射线命中悬浮英文虚拟键盘（优先于巨幕与快捷键列）
        float ku = 0.0f, kv = 0.0f;
        if (!uiConsumedRay &&
            m_theaterUi.IsKeyboardOpen() &&
            cfg.enableControllerPointer &&
            XrInput::RaycastControllerQuad(ctrlState, m_kbdPose, kbdW, kbdH, ku, kv)) {
            uiConsumedRay = true;
            activeCursorSurface = TheaterCursorSurface::VirtualKeyboard;
            cursorState = {true, ku, kv, true};
            m_input.ReleaseTheaterMouse();
            m_theaterUi.SetDockHoverUV(false, 0.0f, 0.0f);
            m_theaterUi.SetKeyboardHoverUV(true, ku, kv);

            if (gripDown && !m_prevKbdGrip) {
                // 在键盘任意位置按住右握把（Grip）直接自由拖动键盘位置
                m_kbdDragging = true;
                m_kbdDragByGrip = true;
                m_kbdDragDist = kbdDistToHead;
                m_theaterUi.SetKeyboardDragging(true);
            } else if (trigDown && !m_prevKbdTrigger) {
                int hitKey = -1;
                const KeyboardHitKind hit = m_theaterUi.HitTestKeyboardUV(ku, kv, hitKey);
                if (hit == KeyboardHitKind::DragBar) {
                    m_kbdDragging = true;
                    m_kbdDragByGrip = false;
                    m_kbdDragDist = kbdDistToHead;
                    m_theaterUi.SetKeyboardDragging(true);
                } else if (hit == KeyboardHitKind::ResetPos) {
                    ResetKeyboardDefaultPoseLocked();
                } else {
                    m_theaterUi.ClickKeyboardUV(ku, kv);
                }
            }
        } else if (!m_kbdDragging) {
            m_theaterUi.SetKeyboardHoverUV(false, 0.0f, 0.0f);
        }

        // 3. 射线命中左侧独立圆形快捷键列（支持摇杆滚动列表 + button/switch 触发 + 键盘圆钮）
        float du = 0.0f, dv = 0.0f;
        if (!uiConsumedRay &&
            cfg.enableControllerPointer &&
            XrInput::RaycastControllerQuad(ctrlState, m_dockPose, dockW, dockH, du, dv)) {
            uiConsumedRay = true;
            activeCursorSurface = TheaterCursorSurface::ShortcutDock;
            cursorState = {true, du, dv, true};
            m_input.ReleaseTheaterMouse();
            m_theaterUi.SetDockHoverUV(true, du, dv);
            m_theaterUi.ScrollDockByStick(ctrlState.rightStickY, cfg.stickDeadzone, dtSec);
            if (trigDown && !m_prevDockTrigger) {
                const bool wasKbdOpen = m_theaterUi.IsKeyboardOpen();
                m_theaterUi.ClickDockUV(du, dv);
                if (!wasKbdOpen && m_theaterUi.IsKeyboardOpen() && !m_kbdCustomPlaced) {
                    ResetKeyboardDefaultPoseLocked();
                }
            }
        } else {
            m_theaterUi.SetDockHoverUV(false, 0.0f, 0.0f);
        }

        m_prevDockTrigger = trigDown;
        m_prevKbdTrigger = trigDown;
        m_prevKbdGrip = gripDown;

        // 4. 射线指向主巨幕：映射光标、完整拖拽（LEFTDOWN -> MOVE -> LEFTUP）与右手摇杆鼠标滚轮
        if (!uiConsumedRay) {
            cursorState = m_input.UpdateTheaterCursor(
                ctrlState,
                m_theaterPose,
                quadW,
                quadH,
                scDesc.OutputWindow,
                cfg.enableControllerPointer,
                cfg.showDesktopCursorInTheater,
                dtSec,
                cfg.stickDeadzone);
            if (cursorState.visible) {
                activeCursorSurface = TheaterCursorSurface::TheaterQuad;
            }
        }

        // 按脏标记上传左侧圆形快捷键列与虚拟键盘纹理到 OpenXR Swapchain
        if (EnsureTheaterUiSwapchainsLocked()) {
            if (m_theaterUi.RenderDockIfDirty() && m_dockSwapchain != XR_NULL_HANDLE) {
                uint32_t dIdx = 0;
                XrSwapchainImageAcquireInfo acq{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                if (XR_SUCCEEDED(xrAcquireSwapchainImage(m_dockSwapchain, &acq, &dIdx)) && dIdx < m_dockImages.size()) {
                    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                    wait.timeout = 4000000;
                    if (XR_SUCCEEDED(xrWaitSwapchainImage(m_dockSwapchain, &wait))) {
                        m_context->UpdateSubresource(
                            m_dockImages[dIdx].texture, 0, nullptr,
                            m_theaterUi.GetDockPixelsBGRA(), TheaterOverlayUI::kDockWidth * 4, 0);
                        m_context->Flush();
                    }
                    XrSwapchainImageReleaseInfo rel{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                    xrReleaseSwapchainImage(m_dockSwapchain, &rel);
                }
            }
            if (m_theaterUi.IsKeyboardOpen() &&
                m_theaterUi.RenderKeyboardIfDirty() &&
                m_kbdSwapchain != XR_NULL_HANDLE) {
                uint32_t kIdx = 0;
                XrSwapchainImageAcquireInfo acq{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                if (XR_SUCCEEDED(xrAcquireSwapchainImage(m_kbdSwapchain, &acq, &kIdx)) && kIdx < m_kbdImages.size()) {
                    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                    wait.timeout = 4000000;
                    if (XR_SUCCEEDED(xrWaitSwapchainImage(m_kbdSwapchain, &wait))) {
                        m_context->UpdateSubresource(
                            m_kbdImages[kIdx].texture, 0, nullptr,
                            m_theaterUi.GetKeyboardPixelsBGRA(), TheaterOverlayUI::kKbdWidth * 4, 0);
                        m_context->Flush();
                    }
                    XrSwapchainImageReleaseInfo rel{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                    xrReleaseSwapchainImage(m_kbdSwapchain, &rel);
                }
            }
        }
    } else {
        m_prevDockTrigger = false;
        m_prevKbdTrigger = false;
        m_prevKbdGrip = false;
        m_kbdDragging = false;
        m_theaterUi.SetKeyboardDragging(false);
        m_input.ReleaseTheaterMouse();
    }

    if (mode == VRMode::Projection) {
        if (!EnsureSwapchainLocked(bbDesc)) {
            return false;
        }
    } else {
        const float settledDist = std::max(0.80f, GetLiveTheaterDistance());
        if (!EnsureTheaterSwapchainLocked(bbDesc, settledDist, baseQuadH, quadAspect, canBlitBackBuffer)) {
            return false;
        }
    }

    if (!m_frameReady) {
        return false;
    }

    // Always call xrBeginFrame FIRST on Render Thread and pair 1:1 with xrEndFrame.
    XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
    XrResult res = xrBeginFrame(m_session, &beginInfo);
    if (XR_FAILED(res)) {
        ++m_errorCount;
        m_frameReady = false;
        m_waiterCv.notify_all();
        return false;
    }

    if (!m_readyShouldRender) {
        XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
        endInfo.displayTime = m_readyDisplayTime;
        endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        endInfo.layerCount = 0;
        endInfo.layers = nullptr;
        xrEndFrame(m_session, &endInfo);
        ++m_hiddenFrames;
        m_frameReady = false;
        m_waiterCv.notify_all();
        return false;
    }

    LARGE_INTEGER freq{}, t0{}, t1{}, t2{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    bool copyOk = false;
    bool submitProj = false;
    const bool panelOpen = m_panel.IsOpen();

    if (mode == VRMode::Projection) {
        const bool afrStereo = GetLiveAfrStereo();
        int curEye = 0;
        RenderedEyeSample eyeSample{};
        const bool popped = PopRenderedEyeSample(eyeSample, cfg.poseQueueMaxDepth);
        bool needInitialBlit = false;
        XrPosef candidatePose{};
        XrVector3f candidateMidPos{};
        XrFovf candidateFov{};

        if (popped) {
            curEye = afrStereo ? ((eyeSample.eyeIndex == 1) ? 1 : 0) : 0;
            candidatePose = eyeSample.pose;
            candidateMidPos = eyeSample.midPos;
            candidateFov = eyeSample.fov;
        } else {
            // RenderView did not produce a new eye sample before this Present;
            // keep g_expectedEye aligned with RenderView and target the last rendered eye
            // only if its initial slice has not been populated yet.
            std::lock_guard<std::mutex> slock(m_sampleMutex);
            curEye = afrStereo ? ((g_expectedEye == 1) ? 0 : 1) : 0;
            if (!m_eyeTexValid[curEye]) {
                needInitialBlit = true;
                if (m_readyViewsValid) {
                    candidatePose = m_readyViews[curEye].pose;
                    candidateMidPos = {
                        0.5f * (m_readyViews[0].pose.position.x + m_readyViews[1].pose.position.x),
                        0.5f * (m_readyViews[0].pose.position.y + m_readyViews[1].pose.position.y),
                        0.5f * (m_readyViews[0].pose.position.z + m_readyViews[1].pose.position.z),
                    };
                    candidateFov = m_readyViews[curEye].fov;
                } else {
                    candidatePose.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
                }
            }
        }

        if (popped || needInitialBlit) {
            // Blit current eye's backBuffer into persistent m_eyeTex[curEye] (m_recWidth x m_recHeight)
            bool blitOk = false;
            if (canBlitBackBuffer && backBuffer) {
                blitOk = BlitBackBufferToEyeLocked(backBuffer.Get(), bbDesc, curEye);
                if (!blitOk) {
                    ++m_errorCount;
                    Logger::Instance().LogRateLimited(
                        LogLevel::Warn, m_lastErrLogMs, 5000,
                        "OpenXR: BlitBackBufferToEyeLocked failed in Projection (eye=%d)", curEye);
                }
            }

            if (blitOk) {
                m_eyeTexPose[curEye] = candidatePose;
                m_eyeTexMidPos[curEye] = candidateMidPos;
                m_eyeTexFov[curEye] = candidateFov;
                m_eyeTexValid[curEye] = true;
                if (!afrStereo) {
                    m_eyeTexPose[1] = m_eyeTexPose[0];
                    m_eyeTexMidPos[1] = m_eyeTexMidPos[0];
                    m_eyeTexFov[1] = m_eyeTexFov[0];
                    m_eyeTexValid[1] = true;
                }
            }

            if (blitOk && m_eyeTexValid[0] && m_eyeTexValid[1] && m_eyeTex[0] &&
                (m_eyeTex[1] || !afrStereo)) {
                uint32_t imgIdx = 0;
                XrSwapchainImageAcquireInfo acqInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                res = xrAcquireSwapchainImage(m_swapchain, &acqInfo, &imgIdx);
                if (XR_SUCCEEDED(res) && imgIdx < m_swapchainImages.size()) {
                    XrSwapchainImageWaitInfo waitImg{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                    waitImg.timeout = 4000000; // 4ms bounded wait
                    res = xrWaitSwapchainImage(m_swapchain, &waitImg);
                    if (XR_SUCCEEDED(res)) {
                        ID3D11Texture2D* dstTex = m_swapchainImages[imgIdx].texture;
                        // Copy BOTH eyes into the newly acquired swapchain image to prevent 3-buffer stale slices.
                        // In Mono Sync (!afrStereo), copy eye 0 into both slices for zero cross-frame desync.
                        ID3D11Texture2D* rightSrc = afrStereo ? m_eyeTex[1].Get() : m_eyeTex[0].Get();
                        m_context->CopySubresourceRegion(
                            dstTex, D3D11CalcSubresource(0, 0, 1), 0, 0, 0, m_eyeTex[0].Get(), 0, nullptr);
                        m_context->CopySubresourceRegion(
                            dstTex, D3D11CalcSubresource(0, 1, 1), 0, 0, 0, rightSrc, 0, nullptr);
                        m_context->Flush();
                        m_submittedEyePose[0] = m_eyeTexPose[0];
                        m_submittedEyePose[1] = m_eyeTexPose[1];
                        m_submittedMidPos[0] = m_eyeTexMidPos[0];
                        m_submittedMidPos[1] = m_eyeTexMidPos[1];
                        m_submittedEyeFov[0] = m_eyeTexFov[0];
                        m_submittedEyeFov[1] = m_eyeTexFov[1];
                        m_sliceSubmitted[0] = true;
                        m_sliceSubmitted[1] = true;
                        copyOk = true;
                        submitProj = true;
                    } else {
                        ++m_errorCount;
                    }
                    XrSwapchainImageReleaseInfo relInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                    xrReleaseSwapchainImage(m_swapchain, &relInfo);
                } else {
                    ++m_errorCount;
                }
            }
            if (!copyOk && m_sliceSubmitted[0] && m_sliceSubmitted[1]) {
                copyOk = true;
                submitProj = true;
            }
        } else if (m_sliceSubmitted[0] && m_sliceSubmitted[1]) {
            // No new matched eye sample: re-submit existing m_swapchain so ATW keeps running
            // smoothly without overwriting m_eyeTex[curEye] with an unmatched backBuffer.
            copyOk = true;
            submitProj = true;
        }
    } else {
        if (canBlitBackBuffer && backBuffer && bbDesc.Width >= 320 && bbDesc.Height >= 240) {
            const bool blitOk = BlitBackBufferToTargetLocked(
                backBuffer.Get(),
                bbDesc,
                m_theaterScFormat,
                m_theaterRtv.Get(),
                m_theaterRtvUnorm.Get(),
                m_theaterScWidth,
                m_theaterScHeight);
            if (blitOk) {
                m_theaterTexValid = true;
            } else {
                ++m_errorCount;
                Logger::Instance().LogRateLimited(
                    LogLevel::Warn, m_lastErrLogMs, 5000,
                    "OpenXR: BlitBackBufferToTargetLocked failed in Theater");
            }
        }
        if (m_theaterTexValid && m_theaterTex && m_theaterSwapchain != XR_NULL_HANDLE) {
            uint32_t imgIdx = 0;
            XrSwapchainImageAcquireInfo acqInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            res = xrAcquireSwapchainImage(m_theaterSwapchain, &acqInfo, &imgIdx);
            if (XR_SUCCEEDED(res) && imgIdx < m_theaterImages.size()) {
                XrSwapchainImageWaitInfo waitImg{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                waitImg.timeout = 4000000; // 4ms bounded wait
                const XrResult waitRes = xrWaitSwapchainImage(m_theaterSwapchain, &waitImg);
                if (XR_SUCCEEDED(waitRes)) {
                    ID3D11Texture2D* dstTex = m_theaterImages[imgIdx].texture;
                    const UINT dstSub = D3D11CalcSubresource(0, 0, 1);
                    m_context->CopySubresourceRegion(
                        dstTex, dstSub, 0, 0, 0, m_theaterTex.Get(), 0, nullptr);
                    m_context->Flush();
                } else {
                    ++m_errorCount;
                }
                XrSwapchainImageReleaseInfo relInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                const XrResult relRes = xrReleaseSwapchainImage(m_theaterSwapchain, &relInfo);
                if (XR_SUCCEEDED(waitRes) && XR_SUCCEEDED(relRes)) {
                    copyOk = true;
                } else if (XR_FAILED(relRes)) {
                    ++m_errorCount;
                }
            } else {
                ++m_errorCount;
            }
        }
    }

    QueryPerformanceCounter(&t1);

    XrCompositionLayerQuad quadLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad dockLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad kbdLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad cursorLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad panelLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView projViews[2] = {
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
    };

    const XrCompositionLayerBaseHeader* layers[8] = {};
    const uint32_t maxAllowedLayers = std::min<uint32_t>(8u, std::max<uint32_t>(1u, m_maxLayerCount));
    uint32_t layerCount = 0;

    if (copyOk && submitProj) {
        const bool afrStereo = GetLiveAfrStereo();
        const float ipd = afrStereo ? GetLiveIpdMeters() : 0.0f;
        const bool enable6DoF = GetLive6DoF();
        const bool useDeviceIpd = afrStereo ? GetLiveUseDeviceIpd() : false;
        const float projScale = GetLiveProjectionFovScale();
        const float stereoFovDeg = GetLiveStereoFovDeg();
        for (int i = 0; i < 2; ++i) {
            // Strictly bind each eye slice to its own stored render-time pose so ATW reprojects cleanly.
            XrPosef eyePose = m_submittedEyePose[i];
            if (!enable6DoF || !useDeviceIpd) {
                const XrVector3f anchor = enable6DoF ? m_submittedMidPos[i] : XrVector3f{0.0f, 0.0f, 0.0f};
                Vec3 r{}, u{}, z{};
                QuatToBasisRowMajor(
                    {eyePose.orientation.x,
                     eyePose.orientation.y,
                     eyePose.orientation.z,
                     eyePose.orientation.w},
                    r, u, z);
                const float ipdOffset = (i == 0) ? (-0.5f * ipd) : (0.5f * ipd);
                eyePose.position = {
                    anchor.x + r.x * ipdOffset,
                    anchor.y + r.y * ipdOffset,
                    anchor.z + r.z * ipdOffset,
                };
            }

            projViews[i].pose = eyePose;

            const XrFovf& rawSourceFov = m_readyViewsValid ? m_readyViews[i].fov : m_submittedEyeFov[i];
            StereoFov baseFov{
                rawSourceFov.angleLeft,
                rawSourceFov.angleRight,
                rawSourceFov.angleUp,
                rawSourceFov.angleDown,
            };
            if (m_readyViewsValid && cfg.overrideFOV) {
                StereoFov dummyGame{}, xrFov{};
                ComputeStereoFovForDegrees(baseFov, stereoFovDeg, 1.35f, dummyGame, xrFov);
                baseFov = xrFov;
            }
            const StereoFov scaledFov = ScaleStereoFov(baseFov, projScale);
            projViews[i].fov = {
                scaledFov.angleLeft,
                scaledFov.angleRight,
                scaledFov.angleUp,
                scaledFov.angleDown,
            };

            projViews[i].subImage.swapchain = m_swapchain;
            projViews[i].subImage.imageRect.offset = {0, 0};
            projViews[i].subImage.imageRect.extent = {
                static_cast<int32_t>(m_scWidth),
                static_cast<int32_t>(m_scHeight),
            };
            projViews[i].subImage.imageArrayIndex = static_cast<uint32_t>(i);
        }
        projLayer.layerFlags = 0;
        projLayer.space = m_localSpace;
        projLayer.viewCount = 2;
        projLayer.views = projViews;
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projLayer);
    } else if (mode == VRMode::Theater) {
        if (copyOk && layerCount < maxAllowedLayers && m_theaterSwapchain != XR_NULL_HANDLE) {
            quadLayer.layerFlags = 0;
            quadLayer.space = m_localSpace;
            quadLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quadLayer.subImage.swapchain = m_theaterSwapchain;
            quadLayer.subImage.imageRect.offset = {0, 0};
            quadLayer.subImage.imageRect.extent = {
                static_cast<int32_t>(m_theaterScWidth),
                static_cast<int32_t>(m_theaterScHeight),
            };
            quadLayer.subImage.imageArrayIndex = 0;
            quadLayer.pose = m_theaterPose;
            quadLayer.size = {quadW, quadH};
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quadLayer);

            // 提交左侧独立悬浮圆形快捷键列（预乘透明背景，无矩形大底板）
            if (!m_glideActive &&
                m_dockSwapchain != XR_NULL_HANDLE &&
                layerCount < maxAllowedLayers) {
                dockLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                dockLayer.space = m_localSpace;
                dockLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                dockLayer.subImage.swapchain = m_dockSwapchain;
                dockLayer.subImage.imageRect.offset = {0, 0};
                dockLayer.subImage.imageRect.extent = {
                    TheaterOverlayUI::kDockWidth,
                    TheaterOverlayUI::kDockHeight,
                };
                dockLayer.subImage.imageArrayIndex = 0;
                dockLayer.pose = m_dockPose;
                dockLayer.size = {dockW, dockH};
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&dockLayer);
            }

            // 提交可收起、可自由拖动的悬浮英文虚拟键盘
            if (!m_glideActive &&
                m_theaterUi.IsKeyboardOpen() &&
                m_kbdSwapchain != XR_NULL_HANDLE &&
                layerCount < maxAllowedLayers) {
                kbdLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                kbdLayer.space = m_localSpace;
                kbdLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                kbdLayer.subImage.swapchain = m_kbdSwapchain;
                kbdLayer.subImage.imageRect.offset = {0, 0};
                kbdLayer.subImage.imageRect.extent = {
                    TheaterOverlayUI::kKbdWidth,
                    TheaterOverlayUI::kKbdHeight,
                };
                kbdLayer.subImage.imageArrayIndex = 0;
                kbdLayer.pose = m_kbdPose;
                kbdLayer.size = {kbdW, kbdH};
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&kbdLayer);
            }

            if (!panelOpen &&
                cursorState.visible &&
                activeCursorSurface != TheaterCursorSurface::None &&
                layerCount < maxAllowedLayers &&
                EnsureCursorSwapchainLocked()) {
                XrPosef targetPose = m_theaterPose;
                float targetW = quadW;
                float targetH = quadH;
                float cursorSize = 0.06f;
                float offsetFwd = 0.02f;
                if (activeCursorSurface == TheaterCursorSurface::ShortcutDock) {
                    targetPose = m_dockPose;
                    targetW = dockW;
                    targetH = dockH;
                    cursorSize = 0.045f * dockScale;
                    offsetFwd = 0.015f;
                } else if (activeCursorSurface == TheaterCursorSurface::VirtualKeyboard) {
                    targetPose = m_kbdPose;
                    targetW = kbdW;
                    targetH = kbdH;
                    cursorSize = 0.032f * kbdScale;
                    offsetFwd = 0.012f;
                }

                Vec3 qR{}, qU{}, qNormal{};
                QuatToBasisRowMajor(
                    {targetPose.orientation.x,
                     targetPose.orientation.y,
                     targetPose.orientation.z,
                     targetPose.orientation.w},
                    qR, qU, qNormal);
                const float localX = (cursorState.u - 0.5f) * targetW;
                const float localY = (0.5f - cursorState.v) * targetH;

                cursorLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                cursorLayer.space = m_localSpace;
                cursorLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                cursorLayer.subImage.swapchain = m_cursorSwapchain;
                cursorLayer.subImage.imageRect.offset = {0, 0};
                cursorLayer.subImage.imageRect.extent = {32, 32};
                cursorLayer.subImage.imageArrayIndex = 0;
                cursorLayer.pose.orientation = targetPose.orientation;
                cursorLayer.pose.position = {
                    targetPose.position.x + qR.x * localX + qU.x * localY + qNormal.x * offsetFwd,
                    targetPose.position.y + qR.y * localX + qU.y * localY + qNormal.y * offsetFwd,
                    targetPose.position.z + qR.z * localX + qU.z * localY + qNormal.z * offsetFwd,
                };
                cursorLayer.size = {cursorSize, cursorSize};
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cursorLayer);
            }
        }
    }

    if (panelOpen && m_maxLayerCount >= 3 && EnsurePanelSwapchainLocked() && layerCount < maxAllowedLayers) {
        panelLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        panelLayer.space = m_localSpace;
        panelLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        panelLayer.subImage.swapchain = m_panelSwapchain;
        panelLayer.subImage.imageRect.offset = {0, 0};
        panelLayer.subImage.imageRect.extent = {VrSettingsPanel::kWidth, VrSettingsPanel::kHeight};
        panelLayer.subImage.imageArrayIndex = 0;
        panelLayer.pose = m_panelPose;
        panelLayer.size = {kPanelQuadWidth, kPanelQuadHeight};
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&panelLayer);

        if (panelCursor.visible && EnsureCursorSwapchainLocked() && layerCount < maxAllowedLayers) {
            Vec3 pR{}, pU{}, pN{};
            QuatToBasisRowMajor(
                {m_panelPose.orientation.x, m_panelPose.orientation.y, m_panelPose.orientation.z, m_panelPose.orientation.w},
                pR, pU, pN);
            const float lx = (panelCursor.u - 0.5f) * kPanelQuadWidth;
            const float ly = (0.5f - panelCursor.v) * kPanelQuadHeight;
            const float fwd = 0.02f;

            cursorLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cursorLayer.space = m_localSpace;
            cursorLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cursorLayer.subImage.swapchain = m_cursorSwapchain;
            cursorLayer.subImage.imageRect.offset = {0, 0};
            cursorLayer.subImage.imageRect.extent = {32, 32};
            cursorLayer.subImage.imageArrayIndex = 0;
            cursorLayer.pose.orientation = m_panelPose.orientation;
            cursorLayer.pose.position = {
                m_panelPose.position.x + pR.x * lx + pU.x * ly + pN.x * fwd,
                m_panelPose.position.y + pR.y * lx + pU.y * ly + pN.y * fwd,
                m_panelPose.position.z + pR.z * lx + pU.z * ly + pN.z * fwd,
            };
            cursorLayer.size = {0.04f, 0.04f};
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cursorLayer);
        }
    }

    XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
    endInfo.displayTime = m_readyDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = layerCount;
    endInfo.layers = (layerCount > 0) ? layers : nullptr;

    res = xrEndFrame(m_session, &endInfo);
    if (XR_FAILED(res)) {
        ++m_errorCount;
        Logger::Instance().LogRateLimited(
            LogLevel::Warn, m_lastErrLogMs, 5000,
            "OpenXR: xrEndFrame failed (%d)", static_cast<int>(res));
    }

    QueryPerformanceCounter(&t2);
    m_accumCopyMs += QpcDeltaMs(t0, t1, freq);
    m_accumEndFrameMs += QpcDeltaMs(t1, t2, freq);
    ++m_submittedFrames;

    if (m_submittedFrames % static_cast<uint64_t>(cfg.logFrameInterval) == 0) {
        double n = static_cast<double>(cfg.logFrameInterval);
        double elapsedMs = QpcDeltaMs(m_statsStartQpc, t2, freq);
        m_lastFps = (elapsedMs > 1.0) ? (n * 1000.0 / elapsedMs) : 0.0;
        m_statsStartQpc = t2;
        LOG_INFO("OpenXR Stats [submitted=%llu, hidden=%llu]: fps=%.1f | avg Copy=%.3f ms | avg EndFrame=%.3f ms | cam_updates=%llu | errors=%llu",
                 m_submittedFrames,
                 m_hiddenFrames,
                 m_lastFps,
                 m_accumCopyMs / n,
                 m_accumEndFrameMs / n,
                 static_cast<unsigned long long>(CameraHook::Instance().GetCamUpdateCount()),
                 m_errorCount);
        m_accumCopyMs = 0.0;
        m_accumEndFrameMs = 0.0;
    }

    m_frameReady = false;
    m_waiterCv.notify_all();
    return copyOk;
}

void OpenXRBridge::Shutdown() {
    m_stopInit.store(true, std::memory_order_release);
    if (m_initThread) {
        WaitForSingleObject(m_initThread, 500);
        CloseHandle(m_initThread);
        m_initThread = nullptr;
    }

    if (!m_initialized.load(std::memory_order_acquire) &&
        m_instance == XR_NULL_HANDLE &&
        m_waiterThread == nullptr) {
        return;
    }

    m_initialized.store(false, std::memory_order_release);
    m_sessionRunning.store(false, std::memory_order_release);
    m_stopWaiter.store(true, std::memory_order_release);
    m_waiterCv.notify_all();
    InfantryControls::Instance().ReleaseAll();
    ClearRenderedEyeQueue();

    if (m_waiterThread) {
        DWORD waitRes = WaitForSingleObject(m_waiterThread, 3000);
        if (waitRes != WAIT_OBJECT_0) {
            LOG_WARN("OpenXR: Waiter thread did not exit within 3000ms (wait=%lu); detaching", waitRes);
        }
        CloseHandle(m_waiterThread);
        m_waiterThread = nullptr;
    }

    std::lock_guard<std::mutex> lock(m_xrMutex);
    uint64_t sub = m_submittedFrames;
    uint64_t hid = m_hiddenFrames;
    uint64_t err = m_errorCount;
    DestroyOpenXRLocked();
    LOG_INFO("OpenXR: Shutdown complete (submitted=%llu, hidden=%llu, errors=%llu)", sub, hid, err);
}

std::string OpenXRBridge::GetStatusSummary() const {
    if (!m_initialized.load(std::memory_order_acquire)) {
        return m_initInProgress.load(std::memory_order_acquire)
            ? "xr_init=0 (initializing)"
            : "xr_init=0";
    }
    std::lock_guard<std::mutex> lock(m_xrMutex);
    const VRMode curMode = m_mode.load(std::memory_order_acquire);
    const UINT activeW = (curMode == VRMode::Theater && m_theaterScWidth > 0) ? m_theaterScWidth : m_scWidth;
    const UINT activeH = (curMode == VRMode::Theater && m_theaterScHeight > 0) ? m_theaterScHeight : m_scHeight;
    const DXGI_FORMAT activeFmt =
        (curMode == VRMode::Theater && m_theaterScFormat != DXGI_FORMAT_UNKNOWN) ? m_theaterScFormat : m_scFormat;
    char buf[512];
    std::snprintf(
        buf,
        sizeof(buf),
        "xr_init=%d xr_running=%d state=%d mode=%s system=\"%s\" rec=%ux%u bb=%ux%u(fmt=%d,msaa=%ux) xr_fmt=%d submitted=%llu hidden=%llu errors=%llu",
        m_initialized.load(std::memory_order_acquire) ? 1 : 0,
        m_sessionRunning.load(std::memory_order_acquire) ? 1 : 0,
        static_cast<int>(m_sessionState),
        curMode == VRMode::Theater ? "theater" : "projection",
        m_systemName.empty() ? "none" : m_systemName.c_str(),
        m_recWidth,
        m_recHeight,
        activeW,
        activeH,
        static_cast<int>(m_bbFormat),
        m_bbSampleCount,
        static_cast<int>(activeFmt),
        m_submittedFrames,
        m_hiddenFrames,
        m_errorCount);
    return std::string(buf);
}

std::string OpenXRBridge::GetStereoStatusSummary() const {
    std::lock_guard<std::mutex> lock(m_xrMutex);
    char buf[288];
    std::snprintf(
        buf,
        sizeof(buf),
        "mode=%s slice0=%d slice1=%d fifo_depth=%zu cam_updates=%llu max_layers=%u cursor_tex=%d recenter=(%.2f,%.2f,%.2f)",
        m_mode.load(std::memory_order_acquire) == VRMode::Theater ? "theater" : "projection",
        m_sliceSubmitted[0] ? 1 : 0,
        m_sliceSubmitted[1] ? 1 : 0,
        GetEyeQueueDepth(),
        static_cast<unsigned long long>(CameraHook::Instance().GetCamUpdateCount()),
        m_maxLayerCount,
        m_cursorUploaded ? 1 : 0,
        m_recenterPos.x,
        m_recenterPos.y,
        m_recenterPos.z);
    return std::string(buf);
}

std::string OpenXRBridge::GetPerfSummary() const {
    std::lock_guard<std::mutex> lock(m_xrMutex);
    const VRMode curMode = m_mode.load(std::memory_order_acquire);
    const UINT activeW = (curMode == VRMode::Theater && m_theaterScWidth > 0) ? m_theaterScWidth : m_scWidth;
    const UINT activeH = (curMode == VRMode::Theater && m_theaterScHeight > 0) ? m_theaterScHeight : m_scHeight;
    char buf[288];
    std::snprintf(
        buf,
        sizeof(buf),
        "fps=%.1f submitted=%llu hidden=%llu fifo_depth=%zu cam_updates=%llu bb=%ux%u errors=%llu",
        m_lastFps,
        m_submittedFrames,
        m_hiddenFrames,
        GetEyeQueueDepth(),
        static_cast<unsigned long long>(CameraHook::Instance().GetCamUpdateCount()),
        activeW,
        activeH,
        m_errorCount);
    return std::string(buf);
}

} // namespace bf1vr
