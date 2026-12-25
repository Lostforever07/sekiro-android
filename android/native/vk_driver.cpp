// Custom Vulkan driver loader via libadrenotools (BSD-2-Clause) for Shadow of the Tomb Raider Android.
// Supports:
//   - SOTTR_VK_DRIVER=auto   : Auto-select bundled Mesa Turnip ONLY on Adreno 6xx; System Vulkan on
//                            Adreno 7xx/8xx and Mali/Immortalis/Xclipse.
//   - SOTTR_VK_DRIVER=turnip : Force bundled Mesa Turnip (libvulkan_turnip.so).
//   - SOTTR_VK_DRIVER=system : Force stock System Vulkan driver.
//   - SOTTR_VK_DRIVER_DIR + SOTTR_VK_DRIVER_LIB : Load user-imported custom Vulkan driver (.zip/.so)
//                            via libadrenotools with safe automatic fallback to System Vulkan.
//
// Two-stage SELinux-safe GPU detection: /sys/class/kgsl/kgsl-3d0/gpu_model with fallback through
// system libvulkan.so -> vkGetPhysicalDeviceProperties (vendorID == 0x5143).
#include <android/log.h>
#include <dlfcn.h>
#include <unistd.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#ifdef SOTTR_ADRENOTOOLS
#include <adrenotools/driver.h>
#include <vulkan/vulkan.h>
#endif

extern "C" void dxvkAndroidSetInstanceProcAddr(void* entry);
extern "C" void w64_log_error(const char* fmt, ...);   // runtime/src/core.c, always emits

static char g_vk_summary[256] = "Vulkan driver: System (default)";
static char g_vk_gpu[128] = "unknown";
/* dxvk-only-v2: the ACTUAL driver that will serve DXVK 2.7.1, for the
 * per-driver dxvk271 cache namespace (android_main.c; 2.7.1
 * itself has no on-disk DXVK shader/state cache). "system" until a custom or
 * bundled driver passes the adapter probe and is really installed, so
 * Auto, a missing bundled Turnip and every System-driver fallback all
 * cache under the driver that actually ran -- never the one selected. */
static char g_vk_driver_key[160] = "system";

extern "C" const char* sottrGetVulkanDriverSummary(void) { return g_vk_summary; }
static int g_vk_has_bc = -1;
extern "C" const char* sottrGetDetectedGpu(void) { return g_vk_gpu; }
extern "C" int sottrHasVulkanBC(void) { return g_vk_has_bc; }
extern "C" const char* sottrGetVulkanDriverKey(void) { return g_vk_driver_key; }

/* custom-<import id>: an import lives in filesDir/drivers/drv_<time>/,
 * so its directory name is already a stable, unique per-import id
 * (re-importing gets a fresh cache). Sanitised to a path component;
 * the same key the dual-era Java code produced for a normal import, so
 * the same import keeps the same dxvk271 namespace. */
static void setCustomDriverKey(const char* dir) {
    std::string d = dir ? dir : "";
    while (!d.empty() && d.back() == '/') d.pop_back();
    auto slash = d.rfind('/');
    std::string base = slash == std::string::npos ? d : d.substr(slash + 1);
    for (char& c : base)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-')
            c = '_';
    if (base.empty() || base == "." || base == "..") {
        unsigned h = 2166136261u;
        for (char c : d) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
        char hex[16];
        std::snprintf(hex, sizeof hex, "%x", h);
        base = hex;
    }
    std::snprintf(g_vk_driver_key, sizeof g_vk_driver_key, "custom-%s", base.c_str());
}

static void setSummary(const char* fmt, const char* a, const char* b = "", const char* c = "") {
    std::snprintf(g_vk_summary, sizeof(g_vk_summary), fmt, a ? a : "", b ? b : "", c ? c : "");
    __android_log_print(ANDROID_LOG_INFO, "SOTTRRecomp", "%s", g_vk_summary);
}

#ifdef SOTTR_ADRENOTOOLS
static bool probeVulkanDriverHasAdapter(void* gipaRaw, std::string* outName = nullptr) {
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipaRaw);
    if (!gipa) return false;
    auto createInst = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!createInst) return false;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (createInst(&ici, nullptr, &inst) != VK_SUCCESS || !inst) return false;
    auto enumDevs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
    auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
    auto destroyInst = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
    uint32_t count = 0;
    bool ok = enumDevs && enumDevs(inst, &count, nullptr) == VK_SUCCESS && count > 0;
    if (ok && outName && getProps) {
        VkPhysicalDevice dev = VK_NULL_HANDLE;
        uint32_t one = 1;
        if (enumDevs(inst, &one, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE) {
            VkPhysicalDeviceProperties props{};
            getProps(dev, &props);
            *outName = props.deviceName;
        }
    }
    if (destroyInst) destroyInst(inst, nullptr);
    return ok;
}

static std::string readKgslModel() {
    FILE* fp = std::fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
    if (!fp) return {};
    char buf[128]{};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
    std::fclose(fp);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) --n;
    return std::string(buf, n);
}

static std::string querySystemVulkanGpu(uint32_t* outVendorId, uint32_t* outApiVersion) {
    if (outVendorId) *outVendorId = 0;
    if (outApiVersion) *outApiVersion = 0;
    void* sysVk = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!sysVk) return {};
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(sysVk, "vkGetInstanceProcAddr"));
    std::string name;
    if (gipa) {
        auto createInst = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
        if (createInst) {
            VkApplicationInfo app{};
            app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
            app.apiVersion = VK_API_VERSION_1_1;
            VkInstanceCreateInfo ici{};
            ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
            ici.pApplicationInfo = &app;
            VkInstance inst = VK_NULL_HANDLE;
            if (createInst(&ici, nullptr, &inst) == VK_SUCCESS && inst) {
                auto enumDevs = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
                auto getProps = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
                auto getFeats = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(gipa(inst, "vkGetPhysicalDeviceFeatures"));
                auto destroyInst = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
                uint32_t count = 1;
                VkPhysicalDevice dev = VK_NULL_HANDLE;
                if (enumDevs && getProps && enumDevs(inst, &count, &dev) == VK_SUCCESS && count > 0 && dev) {
                    VkPhysicalDeviceProperties props{};
                    getProps(dev, &props);
                    if (outVendorId) *outVendorId = props.vendorID;
                    if (outApiVersion) *outApiVersion = props.apiVersion;
                    name = props.deviceName;
                    if (getFeats) {
                        VkPhysicalDeviceFeatures feats{};
                        getFeats(dev, &feats);
                        g_vk_has_bc = feats.textureCompressionBC ? 1 : 0;
                    }
                    w64_log_error("[driver] sys-vk gpu='%s' vendor=0x%x api=%u.%u bc=%d",
                                  props.deviceName, props.vendorID,
                                  VK_API_VERSION_MAJOR(props.apiVersion),
                                  VK_API_VERSION_MINOR(props.apiVersion),
                                  g_vk_has_bc);
                }
                if (destroyInst) destroyInst(inst, nullptr);
            }
        }
    }
    dlclose(sysVk);
    return name;
}

static bool isTurnipAutoGpu(const std::string& raw, uint32_t vendorId, uint32_t sysApiVersion) {
    if (vendorId != 0 && vendorId != 0x5143) return false; // 0x5143 = Qualcomm
    std::string lower;
    lower.reserve(raw.size());
    for (char c : raw) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    size_t pos = lower.find("adreno");
    if (pos == std::string::npos) return false;
    pos += 6;
    while (pos < lower.size() && !std::isdigit(static_cast<unsigned char>(lower[pos]))) ++pos;
    if (pos >= lower.size()) return false;
    if (lower[pos] == '6') return true; // Adreno 6xx: always Auto-Turnip
    /* Adreno 7xx shipping legacy Vulkan < 1.3 (e.g. Samsung Tab S8 / S22 Adreno 730 on Qualcomm
     * 512.615.98 Vulkan 1.1.128) inherited Auto-Turnip heuristic (SOTTR-unproven);
     * bundled Mesa Turnip provides newer Vulkan. Adreno 7xx >= 1.3 and 8xx
     * (e.g. Odin 3 Adreno 830) stay on System Vulkan. */
    if (lower[pos] == '7' && sysApiVersion > 0 && sysApiVersion < VK_MAKE_API_VERSION(0, 1, 3, 0))
        return true;
    return false;
}
#endif

extern "C" void sottrLoadCustomVulkanDriver(const char* tempDir) {
#ifdef SOTTR_ADRENOTOOLS
    // The custom-driver env is read FIRST: a custom launch does not
    // query the System Vulkan driver at all (kgsl GPU name only), so
    // no second driver is touched in this process before the imported
    // one opens. System/Auto/bundled keep the old two-stage query
    // (vendor id + API version decide Auto-Turnip there).
    const char* extDir = std::getenv("SOTTR_VK_DRIVER_DIR");
    const char* extLib = std::getenv("SOTTR_VK_DRIVER_LIB");
    const char* extName = std::getenv("SOTTR_VK_DRIVER_NAME");
    bool isCustom = (extDir && *extDir && extLib && *extLib);

    uint32_t vendorId = 0, sysApiVersion = 0;
    std::string detectedGpu = readKgslModel();
    if (!isCustom) {
        std::string vkGpu = querySystemVulkanGpu(&vendorId, &sysApiVersion);
        if (detectedGpu.empty()) detectedGpu = vkGpu;
    }
    if (!detectedGpu.empty()) std::snprintf(g_vk_gpu, sizeof(g_vk_gpu), "%s", detectedGpu.c_str());

    Dl_info dli{};
    if (!dladdr(reinterpret_cast<const void*>(&sottrLoadCustomVulkanDriver), &dli) || !dli.dli_fname) return;
    std::string hooks(dli.dli_fname);
    auto slash = hooks.rfind('/');
    if (slash == std::string::npos) return;
    hooks.resize(slash + 1);

    std::string drvDir, drvLib;
    if (isCustom) {
        drvDir = extDir;
        drvLib = extLib;
    } else {
        const char* mode = std::getenv("SOTTR_VK_DRIVER");
        if (!mode || !*mode) mode = "auto";
        if (std::strcmp(mode, "system") == 0) {
            setSummary("Vulkan driver: System (manual, gpu='%s')", detectedGpu.c_str());
            return;
        }
        /* bundled-turnip-v1: extractNativeLibs=false, so the dladdr
         * hooks dir is "base.apk!/lib/arm64-v8a/" -- not a filesystem
         * path, and access() on it always failed, silently falling
         * back to System. Java extracts the bundled driver to private
         * filesDir/bundled_vk and passes SOTTR_BUNDLED_VK_DIR; use
         * that real path. The hooks dir stays the fallback (and is
         * still what adrenotools gets for its hook libraries, as the
         * proven imported-custom path already does). */
        std::string bundledDir = hooks;
        if (const char* bd = std::getenv("SOTTR_BUNDLED_VK_DIR"); bd && *bd) {
            bundledDir = bd;
            if (bundledDir.back() != '/') bundledDir += '/';
        }
        std::string bundled = bundledDir + "libvulkan_turnip.so";
        if (access(bundled.c_str(), R_OK) != 0) {
            w64_log_error("[driver] bundled-turnip-v1 bundled-access=failed path=%s", bundled.c_str());
            setSummary("Vulkan driver: System (no bundled Turnip, gpu='%s')", detectedGpu.c_str());
            return;
        }
        w64_log_error("[driver] bundled-turnip-v1 bundled-access=ok path=%s mode=%s",
                      bundled.c_str(), mode);
        if (std::strcmp(mode, "turnip") == 0) {
            drvDir = bundledDir;
            drvLib = "libvulkan_turnip.so";
        } else {
            if (!isTurnipAutoGpu(detectedGpu, vendorId, sysApiVersion)) {
                setSummary("Vulkan driver: System (auto, gpu='%s')", detectedGpu.c_str());
                return;
            }
            drvDir = bundledDir;
            drvLib = "libvulkan_turnip.so";
        }
    }

    if (!drvDir.empty() && drvDir.back() != '/') drvDir += '/';

    void* h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM,
        tempDir && *tempDir ? tempDir : nullptr, hooks.c_str(), drvDir.c_str(), drvLib.c_str(), nullptr, nullptr);
    w64_log_error("[driver] dxvk-only-v2 driver-open=adrenotools driver=%s%s opened=%d",
                  drvDir.c_str(), drvLib.c_str(), h != nullptr);
    if (!h && isCustom) {
        std::string fullPath = drvDir + drvLib;
        h = dlopen(fullPath.c_str(), RTLD_NOW | RTLD_LOCAL);
        w64_log_error("[driver] dxvk-only-v2 driver-open=adrenotools-failed-direct-dlopen driver=%s opened=%d",
                      fullPath.c_str(), h != nullptr);
    }
    if (h) {
        void* fn = dlsym(h, "vkGetInstanceProcAddr");
        std::string devName;
        if (fn && probeVulkanDriverHasAdapter(fn, &devName)) {
            std::string devLower;
            for (char c : devName) devLower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            if (!isCustom && devLower.find("turnip") == std::string::npos) {
                dlclose(h);
                setSummary("Vulkan driver: System fallback (Turnip hook fell back to '%s', gpu='%s')",
                    devName.empty() ? drvLib.c_str() : devName.c_str(), detectedGpu.c_str());
                return;
            }
            dxvkAndroidSetInstanceProcAddr(fn);
            if (isCustom) setCustomDriverKey(extDir);
            else std::snprintf(g_vk_driver_key, sizeof g_vk_driver_key, "bundled-turnip");
            if (isCustom) {
                std::string full = drvDir + drvLib;
                setSummary("Vulkan driver: Custom '%s' (%s, gpu='%s')",
                    (extName && *extName) ? extName : drvLib.c_str(),
                    full.c_str(), detectedGpu.c_str());
            } else {
                /* Sparse proof, always emitted: the bundled driver
                 * really loaded and passed the adapter probe. */
                w64_log_error("[driver] bundled-turnip-v1 loaded=mesa-turnip device='%s' path=%s%s",
                              devName.c_str(), drvDir.c_str(), drvLib.c_str());
                setSummary("Vulkan driver: Mesa Turnip ('%s', gpu='%s')",
                    devName.empty() ? drvLib.c_str() : devName.c_str(), detectedGpu.c_str());
            }
        } else {
            dlclose(h);
            setSummary("Vulkan driver: System fallback (0 adapters for %s, gpu='%s')", drvLib.c_str(), detectedGpu.c_str());
        }
    } else {
        setSummary("Vulkan driver: System fallback (adrenotools failed for %s, gpu='%s')", drvLib.c_str(), detectedGpu.c_str());
    }
#else
    (void)tempDir;
    setSummary("Vulkan driver: System (libadrenotools disabled)", "");
#endif
}
