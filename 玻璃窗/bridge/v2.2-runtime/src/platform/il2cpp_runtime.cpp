#include "smartp/il2cpp_runtime.h"
#include "smartp/safe_call.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace smartp {

namespace {

constexpr size_t kMaxAssemblyCount = 4096u;
constexpr size_t kMaxMemberWalk = 4096u;
constexpr size_t kMaxHierarchyDepth = 32u;

std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string StripDllSuffix(const std::string& lowerName) {
    constexpr const char* kSuffix = ".dll";
    constexpr size_t kSuffixLen = 4u;
    if (lowerName.size() > kSuffixLen &&
        lowerName.compare(lowerName.size() - kSuffixLen, kSuffixLen, kSuffix) == 0) {
        return lowerName.substr(0, lowerName.size() - kSuffixLen);
    }
    return lowerName;
}

bool ImageNameMatches(const std::string& actual, const char* query) {
    if (query == nullptr || query[0] == '\0') {
        return false;
    }
    if (actual == query) {
        return true;
    }
    const std::string lowActual = ToLowerAscii(actual);
    const std::string lowQuery = ToLowerAscii(query);
    if (lowActual == lowQuery) {
        return true;
    }
    return StripDllSuffix(lowActual) == StripDllSuffix(lowQuery);
}

std::string MakePtrKey(const void* ptr, const char* name, int argCount) {
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "%llX|%d|", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ptr)), argCount);
    std::string key(buf);
    if (name != nullptr) {
        key += name;
    }
    return key;
}

std::string MakeClassKey(const char* imageName, const char* namespaze, const char* className) {
    std::string key;
    key.reserve(96);
    if (imageName != nullptr) {
        key += imageName;
    }
    key.push_back('|');
    if (namespaze != nullptr) {
        key += namespaze;
    }
    key.push_back('|');
    if (className != nullptr) {
        key += className;
    }
    return key;
}

template <typename FnPtr>
bool ResolveOneApi(const ModuleInfo& mod,
                   const char* exportName,
                   FnPtr& outFn,
                   SelfCheckReport& report) {
    outFn = nullptr;
    const uintptr_t addr = FindPeExport(mod, exportName);
    if (addr == 0 || !IsExecutablePtr(reinterpret_cast<const void*>(addr))) {
        report.missingApis.emplace_back(exportName);
        return false;
    }
    outFn = reinterpret_cast<FnPtr>(addr);
    report.resolvedApiCount += 1;
    return true;
}

}  // namespace

bool Il2CppApiTable::IsComplete() const noexcept {
    return domain_get != nullptr &&
           domain_get_assemblies != nullptr &&
           assembly_get_image != nullptr &&
           image_get_name != nullptr &&
           class_from_name != nullptr &&
           class_get_name != nullptr &&
           class_get_parent != nullptr &&
           class_get_method_from_name != nullptr &&
           class_get_methods != nullptr &&
           class_get_field_from_name != nullptr &&
           class_get_fields != nullptr &&
           field_get_offset != nullptr &&
           field_get_flags != nullptr &&
           field_get_name != nullptr &&
           field_static_get_value != nullptr &&
           method_get_name != nullptr &&
           method_get_param_count != nullptr &&
           runtime_class_init != nullptr &&
           thread_attach != nullptr &&
           object_get_class != nullptr &&
           string_chars != nullptr &&
           string_length != nullptr;
}

std::string SelfCheckReport::FormatSummary() const {
    std::ostringstream oss;
    oss << "SelfCheck[" << (ok ? "OK" : "FAIL") << "] "
        << "module=" << (moduleFound ? "found" : "missing")
        << " base=0x" << std::hex << gameAssemblyBase
        << " size=0x" << gameAssemblySize << std::dec
        << " apis=" << resolvedApiCount << "/" << totalApiCount
        << " Assembly-CSharp=" << (assemblyCSharpFound ? "ok" : "missing");

    auto appendList = [&](const char* label, const std::vector<std::string>& items) {
        if (items.empty()) {
            return;
        }
        oss << " " << label << "=[";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) {
                oss << ",";
            }
            oss << items[i];
        }
        oss << "]";
    };

    appendList("missingApis", missingApis);
    appendList("missingOptionalApis", missingOptionalApis);
    appendList("missingClasses", missingClasses);
    appendList("missingMethods", missingMethods);
    appendList("missingFields", missingFields);
    return oss.str();
}

bool Il2CppRuntime::Initialize(const char* gameAssemblyModuleName) {
    Reset();
    const char* targetName =
        (gameAssemblyModuleName != nullptr && gameAssemblyModuleName[0] != '\0')
            ? gameAssemblyModuleName
            : "GameAssembly.dll";

    ModuleInfo mod{};
    if (!GetModuleInfoByName(targetName, mod)) {
        report_.ok = false;
        report_.moduleFound = false;
        report_.diagnostics.push_back(std::string("Module not loaded: ") + targetName);
        return false;
    }

    return InitializeFromModule(mod);
}

bool Il2CppRuntime::InitializeFromModule(const ModuleInfo& mod) {
    Reset();
    if (!mod.IsValid()) {
        report_.ok = false;
        report_.moduleFound = false;
        report_.diagnostics.push_back("Invalid ModuleInfo supplied to Il2CppRuntime");
        return false;
    }

    module_ = mod;
    report_.moduleFound = true;
    report_.gameAssemblyBase = mod.base;
    report_.gameAssemblySize = mod.size;
    report_.totalApiCount = Il2CppApiTable::kRequiredApiCount;

    if (!ResolveAllPlaintextApis(mod, report_)) {
        initialized_ = false;
        report_.ok = false;
        return false;
    }

    initialized_ = true;

    // Attach current native Win32 thread to IL2CPP/GC BEFORE invoking domain_get_assemblies
    // or any other managed runtime API, preventing GC/TLS faults on worker threads.
    AttachCurrentThread();

    // Probe Assembly-CSharp availability as part of baseline report (non-fatal if domain not ready yet,
    // recorded accurately in report_.assemblyCSharpFound).
    const Il2CppImage* csharp = GetAssemblyCSharpImage();
    report_.assemblyCSharpFound = (csharp != nullptr);
    report_.ok = api_.IsComplete() && report_.missingApis.empty();
    return true;
}

void Il2CppRuntime::Reset() {
    ClearCaches();
    initialized_ = false;
    module_ = ModuleInfo{};
    api_ = Il2CppApiTable{};
    report_ = SelfCheckReport{};
}

void Il2CppRuntime::ClearCaches() {
    std::lock_guard<std::mutex> lock(cacheMutex_);
    imageCache_.clear();
    classCache_.clear();
    methodCache_.clear();
    fieldCache_.clear();
}

bool Il2CppRuntime::ResolveAllPlaintextApis(const ModuleInfo& mod, SelfCheckReport& outReport) {
    api_ = Il2CppApiTable{};
    outReport.resolvedApiCount = 0;
    outReport.missingApis.clear();

    // Clean-room plaintext il2cpp_* resolution ONLY (zero obfuscated fallback names).
    bool allOk = true;
    allOk &= ResolveOneApi(mod, "il2cpp_domain_get", api_.domain_get, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_domain_get_assemblies", api_.domain_get_assemblies, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_assembly_get_image", api_.assembly_get_image, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_image_get_name", api_.image_get_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_from_name", api_.class_from_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_name", api_.class_get_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_parent", api_.class_get_parent, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_method_from_name", api_.class_get_method_from_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_methods", api_.class_get_methods, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_field_from_name", api_.class_get_field_from_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_class_get_fields", api_.class_get_fields, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_field_get_offset", api_.field_get_offset, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_field_get_flags", api_.field_get_flags, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_field_get_name", api_.field_get_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_field_static_get_value", api_.field_static_get_value, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_method_get_name", api_.method_get_name, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_method_get_param_count", api_.method_get_param_count, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_runtime_class_init", api_.runtime_class_init, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_thread_attach", api_.thread_attach, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_object_get_class", api_.object_get_class, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_string_chars", api_.string_chars, outReport);
    allOk &= ResolveOneApi(mod, "il2cpp_string_length", api_.string_length, outReport);

    // OPTIONAL introspection exports: resolved into a scratch report so they never affect
    // resolvedApiCount / missingApis / ok. Absence is recorded in missingOptionalApis only.
    SelfCheckReport optionalScratch{};
    auto resolveOptional = [&](const char* name, auto& fnSlot) {
        if (!ResolveOneApi(mod, name, fnSlot, optionalScratch)) {
            outReport.missingOptionalApis.emplace_back(name);
        }
    };
    resolveOptional("il2cpp_image_get_class_count", api_.image_get_class_count);
    resolveOptional("il2cpp_image_get_class", api_.image_get_class);
    resolveOptional("il2cpp_method_get_param_name", api_.method_get_param_name);
    resolveOptional("il2cpp_method_get_param", api_.method_get_param);
    resolveOptional("il2cpp_method_get_return_type", api_.method_get_return_type);
    resolveOptional("il2cpp_type_get_name", api_.type_get_name);
    resolveOptional("il2cpp_field_get_type", api_.field_get_type);
    resolveOptional("il2cpp_class_for_each", api_.class_for_each);

    // Silent best-effort helpers (used when present; absence is harmless).
    ResolveOneApi(mod, "il2cpp_class_get_namespace", api_.class_get_namespace, optionalScratch);
    ResolveOneApi(mod, "il2cpp_class_get_nested_types", api_.class_get_nested_types, optionalScratch);
    ResolveOneApi(mod, "il2cpp_class_from_type", api_.class_from_type, optionalScratch);
    ResolveOneApi(mod, "il2cpp_free", api_.free_ptr, optionalScratch);

    if (!api_.HasClassEnumeration()) {
        outReport.diagnostics.emplace_back(
            "Optional class enumeration unavailable (FindClassesDeclaringMethods disabled)");
    }
    if (!api_.HasSignatureInspection()) {
        outReport.diagnostics.emplace_back(
            "Optional method signature inspection partially or fully unavailable");
    }

    return allOk && api_.IsComplete();
}

bool Il2CppRuntime::ValidateMethodPointer(uintptr_t ptr) const noexcept {
    if (!module_.IsValid() || ptr == 0) {
        return false;
    }
    return IsExecutableInModule(module_, ptr);
}

uintptr_t Il2CppRuntime::ExtractMethodPointer(const MethodInfo* method) const noexcept {
    if (method == nullptr) {
        return 0;
    }
    // Full 64-bit pointer read at MethodInfo + 0x00 (never truncate to uint32_t!).
    uintptr_t methodPtr = 0;
    if (!SafeRead<uintptr_t>(method, methodPtr)) {
        return 0;
    }
    return ValidateMethodPointer(methodPtr) ? methodPtr : 0;
}

Il2CppThread* Il2CppRuntime::AttachCurrentThread() const {
    if (!initialized_) {
        return nullptr;
    }
    Il2CppDomain* domain = nullptr;
    if (!SafeCall0<Il2CppDomain*>(reinterpret_cast<uintptr_t>(api_.domain_get), domain) || domain == nullptr) {
        return nullptr;
    }
    Il2CppThread* thread = nullptr;
    if (!SafeCall1<Il2CppThread*>(reinterpret_cast<uintptr_t>(api_.thread_attach), domain, thread)) {
        return nullptr;
    }
    return thread;
}

const Il2CppImage* Il2CppRuntime::FindImageByName(const char* imageName) {
    if (!initialized_ || imageName == nullptr || imageName[0] == '\0') {
        return nullptr;
    }

    const std::string cacheKey = StripDllSuffix(ToLowerAscii(imageName));
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const auto it = imageCache_.find(cacheKey);
        if (it != imageCache_.end()) {
            return it->second;
        }
    }

    Il2CppDomain* domain = nullptr;
    if (!SafeCall0<Il2CppDomain*>(reinterpret_cast<uintptr_t>(api_.domain_get), domain) || domain == nullptr) {
        return nullptr;
    }

    size_t count = 0;
    const Il2CppAssembly** assemblies = nullptr;
    if (!SafeCall2<const Il2CppAssembly**>(reinterpret_cast<uintptr_t>(api_.domain_get_assemblies),
                                           domain,
                                           &count,
                                           assemblies) ||
        assemblies == nullptr || count == 0) {
        return nullptr;
    }

    if (count > kMaxAssemblyCount) {
        count = kMaxAssemblyCount;
    }

    const Il2CppImage* matched = nullptr;
    for (size_t i = 0; i < count; ++i) {
        void* rawAsm = nullptr;
        if (!SafeReadPtr(assemblies + i, rawAsm) || rawAsm == nullptr) {
            continue;
        }
        const Il2CppImage* img = nullptr;
        if (!SafeCall1<const Il2CppImage*>(reinterpret_cast<uintptr_t>(api_.assembly_get_image), rawAsm, img) ||
            img == nullptr) {
            continue;
        }
        const char* rawName = nullptr;
        if (!SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.image_get_name), img, rawName) ||
            rawName == nullptr) {
            continue;
        }
        std::string actualName;
        if (!SafeReadCString(rawName, actualName, 256)) {
            continue;
        }
        if (ImageNameMatches(actualName, imageName)) {
            matched = img;
            break;
        }
    }

    if (matched != nullptr) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        imageCache_[cacheKey] = matched;
    }
    return matched;
}

const Il2CppImage* Il2CppRuntime::GetAssemblyCSharpImage() {
    return FindImageByName("Assembly-CSharp.dll");
}

Il2CppClass* Il2CppRuntime::FindClass(const char* namespaze,
                                      const char* className,
                                      const char* imageName) {
    if (!initialized_ || className == nullptr || className[0] == '\0') {
        return nullptr;
    }
    const char* ns = (namespaze != nullptr) ? namespaze : "";
    const char* imgName = (imageName != nullptr && imageName[0] != '\0') ? imageName : "Assembly-CSharp.dll";
    const std::string key = MakeClassKey(imgName, ns, className);

    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const auto it = classCache_.find(key);
        if (it != classCache_.end()) {
            return it->second;
        }
    }

    const Il2CppImage* img = FindImageByName(imgName);
    if (img == nullptr) {
        return nullptr;
    }

    Il2CppClass* klass = nullptr;
    if (!SafeCall3<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.class_from_name), img, ns, className, klass) ||
        klass == nullptr) {
        return nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        classCache_[key] = klass;
    }
    return klass;
}

Il2CppClass* Il2CppRuntime::FindClassAnyImage(const char* namespaze, const char* className) {
    if (!initialized_ || className == nullptr || className[0] == '\0') {
        return nullptr;
    }
    const char* ns = (namespaze != nullptr) ? namespaze : "";
    const std::string key = MakeClassKey("*", ns, className);

    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const auto it = classCache_.find(key);
        if (it != classCache_.end()) {
            return it->second;
        }
    }

    // Fast path: Assembly-CSharp first.
    if (Il2CppClass* inCSharp = FindClass(ns, className, "Assembly-CSharp.dll"); inCSharp != nullptr) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        classCache_[key] = inCSharp;
        return inCSharp;
    }

    Il2CppDomain* domain = nullptr;
    if (!SafeCall0<Il2CppDomain*>(reinterpret_cast<uintptr_t>(api_.domain_get), domain) || domain == nullptr) {
        return nullptr;
    }

    size_t count = 0;
    const Il2CppAssembly** assemblies = nullptr;
    if (!SafeCall2<const Il2CppAssembly**>(reinterpret_cast<uintptr_t>(api_.domain_get_assemblies),
                                           domain,
                                           &count,
                                           assemblies) ||
        assemblies == nullptr || count == 0) {
        return nullptr;
    }
    if (count > kMaxAssemblyCount) {
        count = kMaxAssemblyCount;
    }

    Il2CppClass* found = nullptr;
    for (size_t i = 0; i < count; ++i) {
        void* rawAsm = nullptr;
        if (!SafeReadPtr(assemblies + i, rawAsm) || rawAsm == nullptr) {
            continue;
        }
        const Il2CppImage* img = nullptr;
        if (!SafeCall1<const Il2CppImage*>(reinterpret_cast<uintptr_t>(api_.assembly_get_image), rawAsm, img) ||
            img == nullptr) {
            continue;
        }
        Il2CppClass* candidate = nullptr;
        if (SafeCall3<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.class_from_name),
                                    img,
                                    ns,
                                    className,
                                    candidate) &&
            candidate != nullptr) {
            found = candidate;
            break;
        }
    }

    if (found != nullptr) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        classCache_[key] = found;
    }
    return found;
}

Il2CppClass* Il2CppRuntime::FindNestedClass(Il2CppClass* declaringClass, const char* nestedName) const {
    if (!initialized_ || declaringClass == nullptr || nestedName == nullptr || nestedName[0] == '\0' ||
        api_.class_get_nested_types == nullptr) {
        return nullptr;
    }
    void* iter = nullptr;
    for (size_t i = 0; i < kMaxMemberWalk; ++i) {
        Il2CppClass* nested = nullptr;
        if (!SafeCall2<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.class_get_nested_types),
                                     declaringClass,
                                     &iter,
                                     nested) ||
            nested == nullptr) {
            break;
        }
        if (ClassNameOf(nested) == nestedName) {
            return nested;
        }
    }
    return nullptr;
}

Il2CppClass* Il2CppRuntime::ClassFromMethodReturnType(const MethodInfo* method) const {
    if (!initialized_ || method == nullptr ||
        api_.method_get_return_type == nullptr || api_.class_from_type == nullptr) {
        return nullptr;
    }
    const Il2CppType* retType = nullptr;
    if (!SafeCall1<const Il2CppType*>(reinterpret_cast<uintptr_t>(api_.method_get_return_type), method, retType) ||
        retType == nullptr) {
        return nullptr;
    }
    Il2CppClass* klass = nullptr;
    if (!SafeCall1<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.class_from_type), retType, klass)) {
        return nullptr;
    }
    return klass;
}

Il2CppClass* Il2CppRuntime::GetParentClass(Il2CppClass* klass) const {
    if (!initialized_ || klass == nullptr) {
        return nullptr;
    }
    Il2CppClass* parent = nullptr;
    if (!SafeCall1<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.class_get_parent), klass, parent)) {
        return nullptr;
    }
    return parent;
}

std::string Il2CppRuntime::ClassNameOf(Il2CppClass* klass) const {
    if (!initialized_ || klass == nullptr) {
        return {};
    }
    const char* raw = nullptr;
    if (!SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.class_get_name), klass, raw) || raw == nullptr) {
        return {};
    }
    std::string out;
    SafeReadCString(raw, out, 256);
    return out;
}

std::string Il2CppRuntime::ClassNamespaceOf(Il2CppClass* klass) const {
    if (!initialized_ || klass == nullptr || api_.class_get_namespace == nullptr) {
        return {};
    }
    const char* raw = nullptr;
    if (!SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.class_get_namespace), klass, raw) ||
        raw == nullptr) {
        return {};
    }
    std::string out;
    SafeReadCString(raw, out, 256);
    return out;
}

std::string Il2CppRuntime::TypeNameOf(const Il2CppType* type) const {
    if (!initialized_ || type == nullptr || api_.type_get_name == nullptr) {
        return "<unknown>";
    }
    char* raw = nullptr;
    if (!SafeCall1<char*>(reinterpret_cast<uintptr_t>(api_.type_get_name), type, raw) || raw == nullptr) {
        return "<unknown>";
    }
    std::string out;
    const bool ok = SafeReadCString(raw, out, 512);
    if (api_.free_ptr != nullptr) {
        SafeCallVoid1(reinterpret_cast<uintptr_t>(api_.free_ptr), raw);
    }
    return (ok && !out.empty()) ? out : "<unknown>";
}

Il2CppClass* Il2CppRuntime::GetObjectClass(const void* obj) const {
    if (!initialized_ || obj == nullptr) {
        return nullptr;
    }
    Il2CppClass* klass = nullptr;
    if (!SafeCall1<Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.object_get_class),
                                 const_cast<void*>(obj),
                                 klass)) {
        return nullptr;
    }
    return klass;
}

ResolvedMethod Il2CppRuntime::BuildResolvedMethod(const MethodInfo* method, const char* fallbackName) const {
    ResolvedMethod res{};
    if (method == nullptr) {
        return res;
    }
    const uintptr_t methodPtr = ExtractMethodPointer(method);
    if (methodPtr == 0) {
        return res;
    }

    res.methodInfo = method;
    res.methodPointer = methodPtr;
    res.rva = static_cast<uint32_t>(methodPtr - module_.base);

    uint32_t argc = 0;
    if (SafeCall1<uint32_t>(reinterpret_cast<uintptr_t>(api_.method_get_param_count), method, argc)) {
        res.paramCount = argc;
    }

    const char* rawName = nullptr;
    if (SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.method_get_name), method, rawName) &&
        rawName != nullptr) {
        SafeReadCString(rawName, res.name, 256);
    }
    if (res.name.empty() && fallbackName != nullptr) {
        res.name = fallbackName;
    }
    return res;
}

ResolvedMethod Il2CppRuntime::FindMethod(Il2CppClass* klass, const char* methodName, int argCount) {
    if (!initialized_ || klass == nullptr || methodName == nullptr || methodName[0] == '\0') {
        return {};
    }

    const std::string key = MakePtrKey(klass, methodName, argCount);
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const auto it = methodCache_.find(key);
        if (it != methodCache_.end()) {
            return it->second;
        }
    }

    ResolvedMethod found{};
    if (argCount >= 0) {
        const MethodInfo* mi = nullptr;
        if (SafeCall3<const MethodInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_method_from_name),
                                         klass,
                                         methodName,
                                         argCount,
                                         mi) &&
            mi != nullptr) {
            found = BuildResolvedMethod(mi, methodName);
        }
    }

    if (!found.IsValid()) {
        void* iter = nullptr;
        for (size_t i = 0; i < kMaxMemberWalk; ++i) {
            const MethodInfo* mi = nullptr;
            if (!SafeCall2<const MethodInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_methods),
                                              klass,
                                              &iter,
                                              mi) ||
                mi == nullptr) {
                break;
            }
            const char* rawName = nullptr;
            if (!SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.method_get_name), mi, rawName) ||
                rawName == nullptr) {
                continue;
            }
            std::string curName;
            if (!SafeReadCString(rawName, curName, 256) || curName != methodName) {
                continue;
            }
            if (argCount >= 0) {
                uint32_t curArgc = 0;
                if (!SafeCall1<uint32_t>(reinterpret_cast<uintptr_t>(api_.method_get_param_count), mi, curArgc) ||
                    static_cast<int>(curArgc) != argCount) {
                    continue;
                }
            }
            ResolvedMethod candidate = BuildResolvedMethod(mi, methodName);
            if (candidate.IsValid()) {
                found = std::move(candidate);
                break;
            }
        }
    }

    if (found.IsValid()) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        methodCache_[key] = found;
    }
    return found;
}

ResolvedMethod Il2CppRuntime::FindMethodInHierarchy(Il2CppClass* klass, const char* methodName, int argCount) {
    Il2CppClass* cur = klass;
    for (size_t depth = 0; cur != nullptr && depth < kMaxHierarchyDepth; ++depth) {
        ResolvedMethod m = FindMethod(cur, methodName, argCount);
        if (m.IsValid()) {
            return m;
        }
        cur = GetParentClass(cur);
    }
    return {};
}

std::vector<ResolvedMethod> Il2CppRuntime::EnumerateMethods(Il2CppClass* klass) const {
    std::vector<ResolvedMethod> out;
    if (!initialized_ || klass == nullptr) {
        return out;
    }
    void* iter = nullptr;
    for (size_t i = 0; i < kMaxMemberWalk; ++i) {
        const MethodInfo* mi = nullptr;
        if (!SafeCall2<const MethodInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_methods),
                                          klass,
                                          &iter,
                                          mi) ||
            mi == nullptr) {
            break;
        }
        ResolvedMethod rm = BuildResolvedMethod(mi);
        if (rm.IsValid()) {
            out.push_back(std::move(rm));
        }
    }
    return out;
}

std::vector<Il2CppClass*> Il2CppRuntime::FindClassesDeclaringMethods(const Il2CppImage* img,
                                                                     std::initializer_list<const char*> methodNames,
                                                                     size_t maxClasses,
                                                                     std::string* outDiagnostic) {
    std::vector<Il2CppClass*> matches;
    auto setDiag = [&](const std::string& msg) {
        if (outDiagnostic != nullptr) {
            *outDiagnostic = msg;
        }
    };

    if (!initialized_) {
        setDiag("Il2CppRuntime not initialized");
        return matches;
    }
    if (!api_.HasClassEnumeration()) {
        setDiag("Optional exports il2cpp_image_get_class_count/il2cpp_image_get_class missing");
        return matches;
    }

    std::vector<std::string> wanted;
    wanted.reserve(methodNames.size());
    for (const char* n : methodNames) {
        if (n == nullptr || n[0] == '\0') {
            setDiag("Empty method name in query");
            return matches;
        }
        wanted.emplace_back(n);
    }
    if (wanted.empty()) {
        setDiag("No method names supplied");
        return matches;
    }

    const Il2CppImage* image = (img != nullptr) ? img : GetAssemblyCSharpImage();
    if (image == nullptr) {
        setDiag("Assembly-CSharp image not found");
        return matches;
    }

    size_t classCount = 0;
    if (!SafeCall1<size_t>(reinterpret_cast<uintptr_t>(api_.image_get_class_count), image, classCount)) {
        setDiag("il2cpp_image_get_class_count faulted");
        return matches;
    }
    const size_t cap = (maxClasses == 0) ? kDefaultMaxClassScan : maxClasses;
    const bool truncated = classCount > cap;
    const size_t visitCount = truncated ? cap : classCount;

    size_t faults = 0;
    std::vector<bool> seen(wanted.size(), false);
    std::string curName;

    for (size_t idx = 0; idx < visitCount; ++idx) {
        const Il2CppClass* constKlass = nullptr;
        if (!SafeCall2<const Il2CppClass*>(reinterpret_cast<uintptr_t>(api_.image_get_class), image, idx, constKlass)) {
            ++faults;
            continue;
        }
        if (constKlass == nullptr) {
            continue;
        }
        auto* klass = const_cast<Il2CppClass*>(constKlass);

        // Cheap pre-filter: lookup of the first name (searches hierarchy, any arity). Rejects nearly
        // every class without iterating its methods; the declared-only check below is authoritative.
        const MethodInfo* probe = nullptr;
        if (!SafeCall3<const MethodInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_method_from_name),
                                          klass,
                                          wanted[0].c_str(),
                                          -1,
                                          probe)) {
            ++faults;
            continue;
        }
        if (probe == nullptr) {
            continue;
        }

        // Authoritative: iterate methods DECLARED by this class only.
        std::fill(seen.begin(), seen.end(), false);
        size_t seenCount = 0;
        bool faulted = false;
        void* iter = nullptr;
        for (size_t m = 0; m < kMaxMemberWalk && seenCount < wanted.size(); ++m) {
            const MethodInfo* mi = nullptr;
            if (!SafeCall2<const MethodInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_methods), klass, &iter, mi)) {
                faulted = true;
                break;
            }
            if (mi == nullptr) {
                break;
            }
            const char* rawName = nullptr;
            if (!SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.method_get_name), mi, rawName) ||
                rawName == nullptr || !SafeReadCString(rawName, curName, 256)) {
                continue;
            }
            for (size_t w = 0; w < wanted.size(); ++w) {
                if (!seen[w] && curName == wanted[w]) {
                    seen[w] = true;
                    ++seenCount;
                    break;
                }
            }
        }
        if (faulted) {
            ++faults;
            continue;
        }
        if (seenCount == wanted.size()) {
            matches.push_back(klass);
        }
    }

    std::ostringstream oss;
    oss << "FindClassesDeclaringMethods: visited " << visitCount << "/" << classCount << " classes"
        << (truncated ? " (TRUNCATED by cap)" : "") << ", faults=" << faults << ", matches=" << matches.size();
    for (Il2CppClass* k : matches) {
        oss << " [" << ClassNameOf(k) << "]";
    }
    setDiag(oss.str());
    return matches;
}

ResolvedField Il2CppRuntime::BuildResolvedField(FieldInfo* field, const char* fallbackName) const {
    ResolvedField res{};
    if (field == nullptr) {
        return res;
    }
    res.fieldInfo = field;

    size_t offset = 0;
    if (SafeCall1<size_t>(reinterpret_cast<uintptr_t>(api_.field_get_offset), field, offset)) {
        res.offset = offset;
    }

    int flags = 0;
    if (SafeCall1<int>(reinterpret_cast<uintptr_t>(api_.field_get_flags), field, flags)) {
        res.flags = flags;
    }

    const char* rawName = nullptr;
    if (SafeCall1<const char*>(reinterpret_cast<uintptr_t>(api_.field_get_name), field, rawName) &&
        rawName != nullptr) {
        SafeReadCString(rawName, res.name, 256);
    }
    if (res.name.empty() && fallbackName != nullptr) {
        res.name = fallbackName;
    }
    return res;
}

ResolvedField Il2CppRuntime::FindField(Il2CppClass* klass, const char* fieldName) {
    if (!initialized_ || klass == nullptr || fieldName == nullptr || fieldName[0] == '\0') {
        return {};
    }

    const std::string key = MakePtrKey(klass, fieldName, 0);
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const auto it = fieldCache_.find(key);
        if (it != fieldCache_.end()) {
            return it->second;
        }
    }

    FieldInfo* fi = nullptr;
    if (!SafeCall2<FieldInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_field_from_name),
                               klass,
                               fieldName,
                               fi) ||
        fi == nullptr) {
        return {};
    }

    ResolvedField res = BuildResolvedField(fi, fieldName);
    if (res.IsValid()) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        fieldCache_[key] = res;
    }
    return res;
}

ResolvedField Il2CppRuntime::FindFieldInHierarchy(Il2CppClass* klass, const char* fieldName) {
    Il2CppClass* cur = klass;
    for (size_t depth = 0; cur != nullptr && depth < kMaxHierarchyDepth; ++depth) {
        ResolvedField f = FindField(cur, fieldName);
        if (f.IsValid()) {
            return f;
        }
        cur = GetParentClass(cur);
    }
    return {};
}

std::vector<ResolvedField> Il2CppRuntime::EnumerateFields(Il2CppClass* klass) const {
    std::vector<ResolvedField> out;
    if (!initialized_ || klass == nullptr) {
        return out;
    }
    void* iter = nullptr;
    for (size_t i = 0; i < kMaxMemberWalk; ++i) {
        FieldInfo* fi = nullptr;
        if (!SafeCall2<FieldInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_fields), klass, &iter, fi) ||
            fi == nullptr) {
            break;
        }
        out.push_back(BuildResolvedField(fi));
    }
    return out;
}

bool Il2CppRuntime::ReadStaticFieldValue(Il2CppClass* klass, FieldInfo* field, void* outBuffer) const {
    if (!initialized_ || klass == nullptr || field == nullptr || outBuffer == nullptr) {
        return false;
    }
    // Always initialize class static constructor / static_fields storage before reading static values.
    if (!SafeCallVoid1(reinterpret_cast<uintptr_t>(api_.runtime_class_init), klass)) {
        return false;
    }
    return SafeCallVoid2(reinterpret_cast<uintptr_t>(api_.field_static_get_value), field, outBuffer);
}

bool Il2CppRuntime::InspectMethodSignature(const MethodInfo* mi, MethodSignatureInfo& out) const {
    out = MethodSignatureInfo{};
    if (!initialized_ || mi == nullptr) {
        return false;
    }

    if (!SafeReadBytes(mi, out.rawHeader, sizeof(out.rawHeader))) {
        return false;
    }

    out.methodPointer = ExtractMethodPointer(mi);
    if (out.methodPointer != 0 && module_.IsValid() && out.methodPointer >= module_.base) {
        out.rva = static_cast<uint32_t>(out.methodPointer - module_.base);
    }

    out.returnType = "<unknown>";
    if (api_.method_get_return_type != nullptr && api_.type_get_name != nullptr) {
        const Il2CppType* retType = nullptr;
        if (SafeCall1<const Il2CppType*>(reinterpret_cast<uintptr_t>(api_.method_get_return_type), mi, retType) &&
            retType != nullptr) {
            out.returnType = TypeNameOf(retType);
        }
    }

    uint32_t paramCount = 0;
    if (SafeCall1<uint32_t>(reinterpret_cast<uintptr_t>(api_.method_get_param_count), mi, paramCount)) {
        constexpr uint32_t kMaxInspectParams = 64u;
        if (paramCount > kMaxInspectParams) {
            paramCount = kMaxInspectParams;
        }
        out.params.reserve(paramCount);
        for (uint32_t i = 0; i < paramCount; ++i) {
            std::string typeName = "<unknown>";
            if (api_.method_get_param != nullptr && api_.type_get_name != nullptr) {
                const Il2CppType* paramType = nullptr;
                if (SafeCall2<const Il2CppType*>(reinterpret_cast<uintptr_t>(api_.method_get_param),
                                                 mi,
                                                 i,
                                                 paramType) &&
                    paramType != nullptr) {
                    typeName = TypeNameOf(paramType);
                }
            }

            std::string paramName;
            if (api_.method_get_param_name != nullptr) {
                const char* rawParamName = nullptr;
                if (SafeCall2<const char*>(reinterpret_cast<uintptr_t>(api_.method_get_param_name),
                                           mi,
                                           i,
                                           rawParamName) &&
                    rawParamName != nullptr) {
                    SafeReadCString(rawParamName, paramName, 256);
                }
            }
            if (paramName.empty()) {
                paramName = "arg" + std::to_string(i);
            }

            out.params.emplace_back(std::move(typeName), std::move(paramName));
        }
    }

    return true;
}

std::vector<FieldInspectionInfo> Il2CppRuntime::InspectClassFieldsDetailed(Il2CppClass* cls) const {
    std::vector<FieldInspectionInfo> out;
    if (!initialized_ || cls == nullptr) {
        return out;
    }

    void* iter = nullptr;
    for (size_t i = 0; i < kMaxMemberWalk; ++i) {
        FieldInfo* fi = nullptr;
        if (!SafeCall2<FieldInfo*>(reinterpret_cast<uintptr_t>(api_.class_get_fields), cls, &iter, fi) ||
            fi == nullptr) {
            break;
        }

        FieldInspectionInfo info{};
        const ResolvedField rf = BuildResolvedField(fi);
        info.name = rf.name;
        info.offset = rf.offset;
        info.flags = rf.flags;
        info.typeName = "<unknown>";

        if (api_.field_get_type != nullptr && api_.type_get_name != nullptr) {
            const Il2CppType* ft = nullptr;
            if (SafeCall1<const Il2CppType*>(reinterpret_cast<uintptr_t>(api_.field_get_type), fi, ft) &&
                ft != nullptr) {
                info.typeName = TypeNameOf(ft);
            }
        }

        out.push_back(std::move(info));
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> Il2CppRuntime::InspectClassFields(Il2CppClass* cls) const {
    std::vector<std::pair<std::string, std::string>> out;
    const auto detailed = InspectClassFieldsDetailed(cls);
    out.reserve(detailed.size());
    for (const auto& f : detailed) {
        out.emplace_back(f.typeName, f.name);
    }
    return out;
}

bool Il2CppRuntime::ForEachClass(void (*callback)(Il2CppClass* klass, void* userData), void* userData) const {
    if (!initialized_ || callback == nullptr || api_.class_for_each == nullptr) {
        return false;
    }
    return SafeCallVoid2(reinterpret_cast<uintptr_t>(api_.class_for_each),
                         reinterpret_cast<uintptr_t>(callback),
                         userData);
}

bool Il2CppRuntime::ReadIl2CppString(const void* il2cppStrObj, std::string& outUtf8) const {
    outUtf8.clear();
    if (!initialized_ || il2cppStrObj == nullptr) {
        return false;
    }
    auto* strObj = const_cast<Il2CppString*>(static_cast<const Il2CppString*>(il2cppStrObj));
    int32_t len = 0;
    if (!SafeCall1<int32_t>(reinterpret_cast<uintptr_t>(api_.string_length), strObj, len) || len < 0 || len > 16384) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    uint16_t* chars = nullptr;
    if (!SafeCall1<uint16_t*>(reinterpret_cast<uintptr_t>(api_.string_chars), strObj, chars) || chars == nullptr) {
        return false;
    }
    return SafeReadUtf16AsUtf8(chars, static_cast<size_t>(len), outUtf8, static_cast<size_t>(len));
}

}  // namespace smartp
