# AccountService 与 CredentialStore 设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 06 号模块  
**依赖：** 16、17、19、20、21  
**目标：** 冻结账号状态、认证会话、敏感输入、凭证存储、刷新、注销和认证事件的实现规则。

## 1. 设计范围

本模块覆盖 `AccountService`、`AuthSessionManager`、`CredentialStore`、认证插件 `auth.js` 和 UI 之间的边界。它处理扫码、OAuth 浏览器、短信验证码、账号密码和受控 Cookie 导入。

认证协议由 Provider 描述。宿主负责用户操作、敏感输入、请求执行、凭证保管、账号绑定和状态发布。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 凭证位置 | 可复用凭证只进入 OS Secure Storage。SQLite 只保存不透明 credentialRef |
| JS 可见性 | JS 只接收脱敏账号摘要、AuthAction 和不可解引用 sessionRef |
| 敏感输入 | 密码、验证码和 Cookie 使用一次性 SecretHandle，绑定 AuthSessionId 和目标动作 |
| 认证通道 | 认证交换使用 Host 专用通道，普通 `host.http` 不执行凭证交换 |
| 刷新并发 | 同一 Provider 和 AccountId 同时只有一个 refresh flight，其他请求等待结果 |
| authEpoch | 登录成功、刷新成功、注销、权限变化和凭证替换都会更新 authEpoch |
| 登录结果 | 账号资料和可复用凭证验证成功后才进入 Completed |
| 失败隔离 | 一个账号的过期、注销或刷新失败不影响其他账号和本地源 |
| UI 边界 | UI 只接收 AuthViewState、AccountViewState 和操作结果，不接触原始认证响应 |

## 3. 账号状态

```cpp
enum class AccountState {
    LoggedOut,
    Preparing,
    WaitingUserAction,
    Authenticating,
    Validating,
    Active,
    Refreshing,
    Expired,
    ReauthRequired,
    Revoking,
    Revoked,
    Disabled,
    Failed,
};
```

状态含义如下：

- `LoggedOut` 表示没有本地可用账号。
- `Preparing` 表示正在创建认证会话或加载 Provider 能力。
- `WaitingUserAction` 表示需要用户扫码、打开浏览器或输入一次性内容。
- `Authenticating` 表示认证请求已经交给宿主通道。
- `Validating` 表示宿主正在确认账号身份、权限和凭证有效性。
- `Active` 表示普通请求可以按账号策略注入凭证。
- `Refreshing` 表示 AccountService 正在执行单飞刷新。
- `Expired` 表示凭证失效，已经存在刷新结果或待重新授权。
- `ReauthRequired` 表示刷新不能完成，需要用户重新授权。
- `Revoking` 表示注销流程已经开始，新的凭证租约被阻止。
- `Revoked` 表示平台或用户已经撤销账号。
- `Disabled` 表示本地 Provider 或账号被显式停用。
- `Failed` 表示当前操作终止，保留可读错误和重试入口。

## 4. 认证会话

### 4.1 数据结构

```cpp
struct AuthSession {
    AuthSessionId id;
    ProviderId provider;
    std::optional<AccountId> account;
    AuthMethod method;
    AuthSessionState state;
    SteadyTimePoint deadline;
    uint64_t authEpoch;
    std::optional<AuthAction> currentAction;
    std::optional<ServiceError> error;
    bool userInitiated;
};
```

```cpp
enum class AuthSessionState {
    Idle,
    Preparing,
    WaitingUserAction,
    Authenticating,
    Polling,
    Validating,
    Persisting,
    Completed,
    Cancelled,
    Expired,
    Failed,
};
```

AuthSession 只存在于内存和脱敏诊断索引。二维码秘密、授权码、密码、验证码、Cookie 和原始响应不进入 SQLite、插件存储、日志和 ViewState。

### 4.2 状态机

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Preparing: beginLogin
    Preparing --> WaitingUserAction: action ready
    Preparing --> Failed: provider error
    WaitingUserAction --> Authenticating: submit action
    WaitingUserAction --> Expired: action expired
    Authenticating --> Polling: async result
    Authenticating --> Validating: callback received
    Polling --> WaitingUserAction: continue action
    Polling --> Validating: completed
    Validating --> Persisting: identity accepted
    Persisting --> Completed: credential saved
    Validating --> ReauthRequired: credential rejected
    Authenticating --> Cancelled: cancel
    Polling --> Cancelled: cancel
    Validating --> Cancelled: cancel
    Preparing --> Cancelled: cancel
    Preparing --> Failed: deadline
    WaitingUserAction --> Failed: deadline
    Authenticating --> Failed: terminal error
    Polling --> Failed: terminal error
    Validating --> Failed: terminal error
    Persisting --> Failed: storage error
```

任何终态都不能再次提交用户动作。需要重新登录时创建新的 AuthSessionId。

## 5. AuthAction

### 5.1 结构

```cpp
enum class AuthActionKind {
    ShowQrCode,
    OpenBrowser,
    CollectText,
    CollectPassword,
    Poll,
    Confirm,
    Complete,
};

struct AuthField {
    std::string id;
    std::string labelKey;
    AuthFieldType type;
    bool sensitive;
    uint32_t maxLength;
};

struct AuthAction {
    std::string actionId;
    AuthActionKind kind;
    std::string titleKey;
    std::optional<std::string> browserUrl;
    std::optional<BytesRef> qrCodeRef;
    std::vector<AuthField> fields;
    std::optional<uint32_t> pollIntervalMs;
    UtcTimePoint expiresAt;
    std::string requestTemplateId;
};
```

### 5.2 宿主校验

AccountService 在向 UI 展示 AuthAction 前检查：

- browserUrl 的协议、域名和端口符合 Provider Manifest。
- 二维码内容只作为受控图片或脱敏文本资源展示。
- 字段数量、字段类型和最大长度符合 Manifest。
- `expiresAt` 不超过当前 AuthSession deadline。
- requestTemplateId 能在已签名插件版本中解析。
- Poll 间隔和最大轮询次数符合限流策略。

UI 只提交 `actionId` 和用户填写的字段引用。它不能自行构造认证请求。

## 6. 敏感输入和 SecretHandle

```cpp
struct SecretHandle {
    Uuid value;
    AuthSessionId session;
    ProviderId provider;
    std::string actionId;
    SteadyTimePoint expiresAt;
};
```

用户输入经过 UI 受控输入通道交给 AccountService，AccountService 将内容写入短期安全缓冲并返回 SecretHandle。插件和普通日志只看到句柄。

SecretHandle 的规则如下：

- 只能由创建它的 AuthSession 使用。
- 只能用于 Manifest 已声明的目标动作。
- 成功提交、取消、超时或会话终态后立即失效。
- 不写入 SQLite、插件存储、剪贴板、崩溃转储和诊断包。
- 句柄引用的内存使用锁定和清零策略由 CredentialStore Adapter 实现。

## 7. CredentialStore

### 7.1 接口

```cpp
enum class CredentialKind {
    AccessToken,
    RefreshToken,
    CookieJar,
    SessionSecret,
    ProviderKey,
};

struct CredentialRef {
    std::string value;
};

struct CredentialMetadata {
    CredentialRef ref;
    ProviderId provider;
    AccountId account;
    CredentialKind kind;
    UtcTimePoint expiresAt;
    uint64_t authEpoch;
};

class CredentialStore {
public:
    virtual ~CredentialStore() = default;
    virtual Result<CredentialRef> put(CredentialMaterial, CredentialMetadata) = 0;
    virtual Result<CredentialLease> lease(CredentialRef, CredentialScope) = 0;
    virtual Status revoke(CredentialRef) = 0;
    virtual Status erase(CredentialRef) = 0;
    virtual Result<CredentialHealth> health() const = 0;
};
```

`CredentialMaterial` 和 `CredentialLease` 只在宿主安全边界内可见。普通 Provider Host、UI、Repository 和日志系统只能接触 CredentialRef、状态和过期时间。

### 7.2 后端适配

CredentialStore 提供平台无关接口，Arch 首版通过一个本地 Adapter 接入用户选择的安全存储后端。后端选择、服务名称、解锁行为和无图形环境处理记录在 99 待确认决策清单。

CredentialStore Adapter 必须支持：

- 用户会话隔离
- 服务重启后的凭证读取
- 凭证按 Provider 和 AccountId 分区
- 删除和撤销
- 过期时间和 authEpoch 元数据
- 锁定、不可用和用户拒绝的结构化错误

安全存储不可用时，账号进入 CredentialStoreUnavailable 或 ReauthRequired。应用不能把凭证降级保存到 SQLite、普通配置文件或插件存储。

## 8. AccountService

### 8.1 本地接口

```cpp
class AccountService {
public:
    Result<AuthSessionView> beginLogin(
        ProviderId,
        LoginRequest,
        OperationContext);

    Result<AuthSessionView> submitUserAction(
        AuthSessionId,
        UserAction);

    Status cancelLogin(AuthSessionId);
    Result<AccountList> listAccounts() const;
    Result<AccountView> getAccount(AccountId) const;
    Result<void> refresh(AccountId, OperationContext);
    Result<void> logout(AccountId, LogoutMode);
};
```

每个接口生成 operationId。重复提交同一 idempotencyKey 返回当前会话结果，不重复发送非幂等认证请求。

### 8.2 登录流程

```text
beginLogin
  → 校验 Provider、Manifest 和认证方法
  → 创建 AuthSession
  → 调用 auth.js 获取 AuthAction
  → 校验动作并发布 AuthViewState
  → 接收用户动作或一次性输入
  → 宿主专用认证通道执行请求
  → 取得脱敏账号资料和凭证材料
  → 验证账号和权限
  → 写入 CredentialStore
  → 更新 accounts.auth_epoch 和状态
  → 发布 Completed 和 AccountChanged
```

认证请求的原始响应由宿主通道处理。需要 Provider 解析时，只将白名单字段、脱敏资料和 sessionRef 返回给 JS。Provider 不能要求宿主把完整响应正文转交给它。

## 9. 认证方式

### 9.1 OAuth 浏览器

Provider 返回受 Manifest 约束的浏览器地址和回调动作。应用使用系统浏览器打开地址，回调由本地随机 state 和一次性回调端口或受控 URI 方案绑定 AuthSessionId。

回调只接受当前 AuthSession 的 state、Provider 和有效期。重复回调、过期回调和其他 Provider 的回调直接拒绝。

### 9.2 扫码

二维码内容由宿主生成或从认证动作取得。Polling 使用 SafeRead 或认证服务明确允许的轮询操作。轮询次数、间隔、deadline 和取消由 AccountService 控制。

轮询结果只返回待继续、成功、过期和失败。轮询请求不自动携带原始 Cookie 和 Token 到 JS。

### 9.3 短信验证码

发送验证码与校验验证码是两个独立动作。发送动作使用 Never，提交结果不明时返回 OutcomeUnknown。倒计时和重试次数由 AccountService 控制，Provider 不能自行创建无限重试。

验证码通过 SecretHandle 交给宿主认证通道，验证结束后立即清零。

### 9.4 账号密码

密码只进入一次性受控输入通道。AccountService 根据 Provider Manifest 执行字段长度、二次验证和失败次数限制。服务端结果不明时不自动重发密码登录请求。

### 9.5 浏览器 Cookie 导入

Cookie 导入由宿主执行。用户必须明确选择浏览器来源和导入范围，应用只读取用户确认的 Cookie 项，不能扫描整个浏览器目录。

导入后先调用 Provider 的校验动作确认账号和权限，再写入 CredentialStore。验证失败时销毁临时 Cookie 材料。

## 10. 刷新和并发

### 10.1 Refresh Flight

同一 Provider 和 AccountId 的刷新使用单飞结构：

```cpp
struct RefreshKey {
    ProviderId provider;
    AccountId account;
};
```

第一个请求创建 refresh flight，后续请求等待同一结果。刷新成功后递增 authEpoch，旧 CredentialLease、Cookie 分区、私有缓存和 streamRef 全部失效。

### 10.2 失败处理

- 可重试网络错误在父 OperationContext 内有限重试。
- Token 或 Cookie 被平台拒绝时进入 ReauthRequired。
- 需要用户操作时停止自动刷新并发布 LoginRequired。
- Refresh flight 取消后，等待者收到相同的取消结果。
- 刷新结果不能覆盖较新的登录、注销或重新授权结果。

## 11. 注销和账号删除

注销流程如下：

1. AccountService 标记账号为 Revoking，阻止新凭证租约。
2. 取消该账号的 refresh flight 和认证会话。
3. 递增 authEpoch。
4. 调用 Provider 的 logout 动作，结果不明时保留本地撤销状态。
5. 删除 CredentialStore 中的凭证。
6. 使 NetworkService 私有缓存、streamRef 和本地账号来源不可读。
7. 更新 SQLite 账号状态和默认账号选择。
8. 发布 AccountChanged 和 CacheInvalidated。

删除账号不删除本地队列、收藏和播放历史。它们保留 Provider 和稳定 ID，以便用户重新授权后恢复可用性。

## 12. ViewState 和事件

```cpp
struct AuthViewState {
    AuthSessionId session;
    ProviderId provider;
    AccountState state;
    std::optional<AuthActionView> action;
    std::optional<ServiceErrorView> error;
    bool canCancel;
};

struct AccountViewState {
    AccountId account;
    ProviderId provider;
    std::string displayName;
    AccountState state;
    uint64_t authEpoch;
    PermissionSummary permissions;
    bool isDefault;
};
```

事件至少包括 `AuthStateChanged`、`AccountChanged`、`CredentialHealthChanged` 和 `CacheInvalidated`。事件发布遵循 17 的 revision 和快照规则。

## 13. 认证错误

认证层至少区分：

- `AuthMethodUnsupported`
- `AuthActionExpired`
- `AuthUserCancelled`
- `AuthInputInvalid`
- `AuthRateLimited`
- `AuthBrowserCallbackRejected`
- `AuthCredentialRejected`
- `CredentialStoreUnavailable`
- `CredentialExpired`
- `ReauthRequired`
- `OutcomeUnknown`
- `AuthProviderUnavailable`

UI 根据 `messageKey` 和 `userActionRequired` 展示操作。日志只保存 Provider、AccountId 摘要、session、错误码和耗时。

## 14. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| AUTH-02 | OAuth 回调 state 错误、过期和重复回调 | 回调被拒绝，不影响其他会话 |
| AUTH-03 | 扫码轮询、取消、过期和限流 | 轮询有界，取消后句柄失效，不产生后台请求 |
| AUTH-04 | 短信发送后断连、验证码错误和重新输入 | 非幂等请求不重发，SecretHandle 一次性使用 |
| AUTH-05 | 密码输入、日志扫描和崩溃诊断 | 密码不进入 JS、SQLite、日志、剪贴板和诊断包 |
| AUTH-06 | Cookie 导入范围、账号校验和失败清理 | 只读取用户确认项，验证失败后临时材料销毁 |
| AUTH-07 | 并发播放请求触发同一账号刷新 | 只有一个 refresh flight，等待者共享结果 |
| AUTH-08 | 注销期间迟到网络响应和播放分段 | authEpoch 递增，旧租约、缓存和 streamRef 全部失效 |
| AUTH-09 | CredentialStore 不可用、锁定和用户拒绝 | 不降级落盘，账号进入可读的 ReauthRequired 或存储错误 |
| AUTH-10 | 多账号同时登录和默认账号切换 | 账号、凭证、缓存和来源候选互不串联 |
