export module ToneFerry.Core.Plugin:OfficialPluginLoad;

import std;
import :OfficialPluginPackage;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::plugin
{

inline constexpr std::string_view kOfficialLocalQuickJsVersion     = "0.18.0";
inline constexpr std::string_view kOfficialLocalHostApiVersion     = "1.0";
inline constexpr std::string_view kOfficialLocalProviderApiVersion = "1.0";

/**
 * @brief Specifies the maximum Host API exposure.
 * zh_CN: 仅限制可注入的 Host API，不授予对特定资产的访问权限。
 */
struct OfficialLocalHostGrants
{
    bool                             localMedia_ = false;
    bool                             logger_     = false;
    std::optional<StoragePermission> storage_    = std::nullopt;
};

/**
 * @brief Carries an official plugin that passed the pre-execution policy.
 * zh_CN: 插件包已验签，并通过 V0.2 的执行前检查。
 */
class OfficialLocalPluginLoadPlan
{
public:
    [[nodiscard]] ProviderManifest manifest() const
    {
        return package_.manifest();
    }

    [[nodiscard]] OfficialLocalHostGrants host_grants() const noexcept
    {
        return grants_;
    }

    [[nodiscard]] std::shared_ptr<const std::string> entry_bytes() const noexcept
    {
        return entry_;
    }

    /**
     * @brief Looks up an exact path in the verified bundle.
     * zh_CN: 运行时须另行解析并校验模块标识，不在此处转换路径。
     */
    [[nodiscard]] std::shared_ptr<const std::string> file(std::string_view bundlePath) const noexcept
    {
        return package_.file(bundlePath);
    }

private:
    friend domain::Result<OfficialLocalPluginLoadPlan>
    prepare_official_local_plugin(VerifiedOfficialPlugin package, std::string_view linkedQuickJsVersion);

    OfficialLocalPluginLoadPlan(VerifiedOfficialPlugin package, std::shared_ptr<const std::string> entry,
                                OfficialLocalHostGrants grants)
        : package_(std::move(package)), entry_(std::move(entry)), grants_(grants)
    {
    }

    VerifiedOfficialPlugin             package_;
    std::shared_ptr<const std::string> entry_;
    OfficialLocalHostGrants            grants_;
};

/**
 * @brief Prepares a verified official local plugin for startup.
 * zh_CN: QuickJS-NG 适配器必须提供实际链接的运行时版本，不使用包内声明替代。
 * zh_CN: 仅在签名验证之后、创建 JS Context 或注入 Host API 之前调用。
 */
[[nodiscard]] domain::Result<OfficialLocalPluginLoadPlan>
prepare_official_local_plugin(VerifiedOfficialPlugin package, std::string_view linkedQuickJsVersion);

} /* namespace tone_ferry::core::plugin */
