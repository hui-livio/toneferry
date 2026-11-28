# UI Presentation Contract 与桌面交互设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 07 号模块  
**依赖：** 02、04、17、18、21、22  
**目标：** 冻结 Qt Widgets UI 与 Application Service 之间的 ViewState、Command、事件、页面状态、错误呈现、键盘无障碍和主题规则。

## 1. 设计范围

本模块定义 UI 看到的只读状态和 UI 发出的用户意图。Presenter 负责把 Core 快照和事件转换成 ViewState，把用户操作转换成 Application Command。

UI 不访问 FFmpeg、AudioRuntime、NetworkService、SQLite、QuickJS、CredentialStore、Token、Cookie、已授权文件路径和插件对象。文件选择器可以把用户刚刚选择的路径作为一次性用户意图交给 Application Service。UI 只持有 ViewState、短期表单状态和订阅句柄。

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 状态来源 | ViewState 来自 Application Service 快照和事件，事件丢失时重新读取快照 |
| 命令 | 所有用户操作转换成类型化 Command，携带 operationId 和 expected revision |
| 异步 | 页面显示阶段状态、部分结果、可取消操作和错误恢复入口 |
| 播放 | Bottom Player 和 MPRIS 都提交 PlayerCommand，读取同一 PlaybackSnapshot |
| 搜索 | 搜索输入去抖，结果按 operationId 和 revision 更新，旧搜索不能覆盖新搜索 |
| 队列 | 队列编辑使用 revision 乐观并发检查，冲突时重新加载并提示用户 |
| 错误 | 根据 ErrorCode、messageKey、retryable 和 userActionRequired 呈现 |
| 主题 | 使用设计 Token 支持浅色、深色、高对比和字体缩放 |
| 无障碍 | 所有可操作控件提供名称、角色、状态、快捷键和焦点顺序 |
| 桌面 | 首版使用 Qt Widgets 和固定 Bottom Player，复杂动效后置 |

## 3. UI 分层

```text
Qt View
  ↓ 用户输入和只读绑定
Presenter / ViewModel
  ↓ Command / Snapshot / Event
Application Service Facade
  ↓
Core、Plugin、Account、Repository、AudioRuntime
```

Presenter 只保存页面需要的派生状态。它不复制可变领域对象，也不执行网络、数据库、解码和插件调用。

### 3.1 Presenter 生命周期

```text
创建页面
  → 读取初始 Snapshot
  → 订阅相关 EventFilter
  → 转换为 ViewState
  → 接收用户 Command
  → 更新进行中任务
  → 收到事件后合并 revision
  → 页面销毁时取消订阅和未完成页面任务
```

页面销毁只取消页面发起的读取和搜索操作。播放、登录和安装插件等全局操作由全局任务模型继续管理。

## 4. Command 契约

### 4.1 CommandEnvelope

```cpp
struct UiCommandMetadata {
    OperationId operation;
    std::optional<std::string> idempotencyKey;
    std::optional<AggregateRevision> expectedRevision;
    UtcTimePoint submittedAt;
};

struct UiCommandEnvelope {
    UiCommandMetadata metadata;
    std::variant<
        PlayItemCommand,
        PauseCommand,
        ResumeCommand,
        StopCommand,
        SeekCommand,
        NextCommand,
        PreviousCommand,
        AddToQueueCommand,
        MoveQueueItemCommand,
        RemoveQueueItemCommand,
        SetFavoriteCommand,
        SearchCommand,
        CancelOperationCommand,
        LoginCommand,
        SubmitAuthActionCommand,
        InstallPluginCommand,
        SetOutputDeviceCommand,
        SetThemeCommand
    > payload;
};
```

Command 的返回值包含 accepted、operationId、当前快照或结构化错误。UI 不根据按钮点击结果推测最终状态，最终状态以事件和快照为准。

### 4.2 Command 处理规则

- Command 进入对应 Application Service 的执行域。
- expectedRevision 不匹配时返回 Conflict 和最新快照。
- Command 被取消后不再产生新的用户可见成功状态。
- 同一 idempotencyKey 重复提交时返回第一次操作的结果。
- Command 错误显示在发起它的页面或全局任务区域，不复制到多个页面。

## 5. AppShellViewState

```cpp
struct AppShellViewState {
    NavigationItem selectedNavigation;
    PlaybackViewState bottomPlayer;
    GlobalTaskViewState globalTasks;
    ConnectionViewState connection;
    ThemeViewState theme;
    bool windowActive;
};
```

AppShell 负责主导航、Bottom Player、全局任务、全局错误和连接状态。页面 ViewState 由页面 Presenter 管理。

## 6. 页面 ViewState

### 6.1 首页

```cpp
struct HomeViewState {
    PageLoadState state;
    std::optional<QueueSummaryView> queue;
    std::optional<RecentTrackList> recent;
    std::vector<ProviderSummaryView> providers;
    std::optional<ServiceErrorView> error;
    bool canPlaySample;
    bool canOpenFile;
};
```

首页至少呈现：

- 首次启动的播放样例和打开文件
- 已恢复队列和继续播放
- 本地 Provider 状态
- 在线 Provider 的可用、登录和停用状态
- 当前错误的原因和可执行操作

### 6.2 搜索

```cpp
struct SearchViewState {
    std::string query;
    SearchPhase phase;
    OperationId operation;
    std::vector<SearchGroupView> groups;
    std::vector<ProviderSearchStatusView> providerStatus;
    std::optional<std::string> continuation;
    std::optional<ServiceErrorView> error;
    bool canCancel;
    bool canLoadMore;
};
```

`SearchPhase` 至少包含 `Idle`、`Debouncing`、`Searching`、`Partial`、`Complete`、`Empty`、`Failed` 和 `Cancelled`。

搜索输入采用 250 ms 去抖。新 operationId 创建后，旧结果不再更新当前列表。Provider 部分失败显示在来源状态区域，其他 Provider 的结果可以继续使用。

### 6.3 队列

```cpp
struct QueueViewState {
    AggregateRevision revision;
    std::vector<QueueItemView> items;
    std::optional<QueueItemId> current;
    RepeatMode repeat;
    bool shuffle;
    bool editMode;
    std::optional<ServiceErrorView> error;
};
```

拖动排序先在 ViewState 中显示本地预览，提交时携带原 revision。服务端返回 Conflict 时恢复最新队列并提示重新操作。删除当前项要显示下一项选择结果和播放状态。

### 6.4 播放详情

```cpp
struct PlaybackViewState {
    PlaybackSnapshot snapshot;
    TrackView track;
    SourceView source;
    LyricsViewState lyrics;
    BufferView buffer;
    DeviceRouteView route;
    std::vector<SourceOptionView> alternatives;
};
```

播放详情展示当前来源、来源质量、登录状态、缓冲阶段、设备路由和可用来源。来源切换期间禁用重复提交，保留取消和停止操作。

### 6.5 收藏

收藏页面使用本地收藏实体。来源失效时保留曲目标题、艺人、专辑和错误原因，提供播放、重新选择来源、加入队列和取消收藏。

### 6.6 插件管理

```cpp
struct PluginViewState {
    PluginId plugin;
    std::string displayName;
    std::string version;
    PluginLifecycleState state;
    std::vector<CapabilityView> capabilities;
    PermissionSummary permissions;
    HealthView health;
    std::optional<ProgressView> operation;
    std::optional<ServiceErrorView> error;
};
```

插件管理显示签名状态、版本、权限、启用状态、最近错误和回滚入口。权限摘要只显示可读信息，不显示内部路径、签名头和凭证内容。

### 6.7 认证页面

```cpp
struct AuthPageViewState {
    AuthViewState session;
    std::vector<AccountViewState> accounts;
    bool canSwitchAccount;
    bool canCancel;
};
```

认证页面只渲染 AuthActionView。密码、验证码和 Cookie 通过受控输入控件提交，页面不保存明文副本，不提供复制到剪贴板的操作。

### 6.8 统一设置页面

设置是一个统一的顶层页面。页面内部使用左侧分类导航或窄型分段导航，分类包括播放、设备、网络、音源、账号、外观和诊断。分类切换只改变设置内容区域，不创建独立的顶层页面。

```cpp
struct SettingsViewState {
    SettingsCategory selectedCategory;
    PlaybackSettingsView playback;
    DeviceSettingsView device;
    NetworkSettingsView network;
    ProviderSettingsView providers;
    AccountSettingsView accounts;
    AppearanceSettingsView appearance;
    DiagnosticsSettingsView diagnostics;
};
```

设置页共享一个保存状态、错误区域和恢复入口。每个分类的修改都通过 SettingsCommand 提交，保存成功后更新 settings revision。跨分类的设置变更按单个用户操作提交，避免页面之间出现临时不一致。

设备分类显示设备 ID 的用户友好名称、当前实际设备、选择策略和设备错误。音源和账号分类分别显示 Provider 状态、登录状态、权限和注销入口。诊断分类显示脱敏日志导出、插件健康状态和数据库恢复入口。

应用菜单只提供打开统一设置页的入口。播放、设备、网络、音源、账号、外观和诊断不作为顶层菜单页面导出。

固定设备不可用时显示暂停状态和重新选择入口。平台不支持固定路由时隐藏不可用选项，保留系统默认策略。

## 7. Bottom Player

Bottom Player 始终显示：

- 当前曲目和艺人
- 播放状态和缓冲状态
- 播放、暂停、上一首、下一首
- 进度和可 seek 状态
- 音量和静音
- 当前来源和设备状态

按钮操作统一转换为 PlayerCommand。进度条拖动使用预览位置，释放后提交一个 SeekCommand。拖动期间只显示本地预览，不直接修改 Core 时钟。

播放失败时显示来源、错误原因、重试、切换来源和登录入口。错误区域不能遮挡全局播放控制。

## 8. 错误呈现

### 8.1 ServiceErrorView

```cpp
struct ServiceErrorView {
    ErrorCode code;
    std::string titleKey;
    std::string messageKey;
    ErrorSeverity severity;
    bool retryable;
    bool userActionRequired;
    std::vector<UserActionView> actions;
    std::string diagnosticId;
};
```

错误转换规则如下：

| ErrorCode | UI 行为 |
|---|---|
| Cancelled | 收起进度状态，保留当前页面 |
| DeadlineExceeded | 显示重试入口和耗时阶段 |
| Unauthorized / ReauthRequired | 显示登录或重新授权 |
| RateLimited | 显示稍后重试和 Provider 状态 |
| ProviderUnavailable | 保留其他来源结果 |
| ResolveFailed | 显示换源和重试 |
| DecodeFailed | 显示来源不可播放和手动换源 |
| AudioDeviceUnavailable | 显示设备选择和暂停状态 |
| StorageFailure | 显示保存失败和诊断入口 |
| IntegrityFailure | 停用受影响插件或数据库恢复入口 |
| OutcomeUnknown | 显示检查状态或重新开始，不自动重复提交 |

错误文案由 messageKey 本地化。`safeDetails` 只用于诊断摘要和可读字段。

### 8.2 全局任务

安装插件、登录、搜索和数据库恢复等操作进入 GlobalTaskViewState。每个任务显示阶段、进度、可取消性、错误和完成时间。全局任务不使用无限旋转代替阶段状态。

## 9. 事件和快照合并

Presenter 保存每个聚合最近的 revision。收到事件时执行：

```text
事件 aggregateId 不匹配 → 忽略
revision <= lastRevision → 忽略
revision == lastRevision + 1 → 合并事件
revision > lastRevision + 1 → 请求完整快照
```

快照读取后覆盖对应聚合的 ViewState，再恢复事件订阅。事件回调不能直接修改控件状态，必须通过 Presenter 的状态更新路径。

## 10. 键盘、焦点和无障碍

### 10.1 快捷键

| 快捷键 | 操作 |
|---|---|
| Space | 播放或暂停 |
| Ctrl+K | 聚焦搜索 |
| Ctrl+L | 聚焦当前队列 |
| Ctrl+Enter | 播放当前选中项 |
| Ctrl+Shift+Q | 加入队列 |
| Left / Right | 小步 seek |
| Shift+Left / Shift+Right | 大步 seek |
| Up / Down | 移动列表选择 |
| Enter | 执行默认操作 |
| Esc | 取消当前页面操作或关闭弹层 |

快捷键冲突时以文本输入和系统窗口快捷键优先。每个快捷键可以在设置中查看，首版不提供完全自定义。

### 10.2 无障碍

- 控件提供稳定 objectName、accessibleName、accessibleDescription 和 role。
- 播放状态、缓冲和错误通过可读状态区域通知。
- 颜色不作为唯一状态区分方式。
- 焦点移动到新页面的标题或主要内容区域。
- 弹层关闭后恢复打开它的控件焦点。
- 列表项支持键盘选择、上下移动和删除确认。
- 字体缩放不能裁剪播放控制和错误操作。

## 11. 主题和设计 Token

```cpp
struct ThemeTokens {
    Color background;
    Color surface;
    Color elevatedSurface;
    Color textPrimary;
    Color textSecondary;
    Color accent;
    Color accentStrong;
    Color error;
    Color warning;
    Color success;
    Color focusRing;
    int spacingUnit;
    int cornerRadius;
    int controlHeight;
};
```

浅色和深色主题共享布局和语义 Token，只替换颜色值和阴影策略。高对比主题提高边框、焦点环和文本对比度，不能依赖背景渐变区分层级。

应用 Logo、窗口图标和安装包图标使用 `assets/branding` 中的纯图形 SVG 和 ICO。UI 不在运行时修改图标颜色。

## 12. MPRIS 映射

MPRIS 适配器直接消费 PlaybackSnapshot 和 TrackView：

- `PlaybackStatus` 来自 Playing、Paused 和 Stopped。
- `Metadata` 使用 TrackId、标题、艺人、专辑和时长。
- `Position` 使用 AudioClock 的 positionMs。
- `CanSeek` 使用 snapshot.canSeek。
- `Volume` 与线性音量保持一致。
- `SetPosition` 携带当前 TrackId，不匹配时忽略。
- `Next`、`Previous`、`PlayPause` 和 `Stop` 转换为同一套 PlayerCommand。

MPRIS 不获得临时 URL、Cookie、Token、本地完整路径和插件句柄。

## 13. 契约验收

| ID | 场景 | 必须观察到 |
|---|---|---|
| UI-01 | 页面首次加载、事件丢失和快照跳号 | Presenter 请求快照恢复，旧事件不能覆盖新状态 |
| UI-02 | 快速连续搜索和取消 | 旧 operation 结果不覆盖新搜索，取消后不显示完成状态 |
| UI-03 | 队列拖动、删除和 revision 冲突 | 冲突时恢复最新队列并提示用户，不能静默覆盖 |
| UI-04 | 播放、暂停、seek、切源和设备错误 | Bottom Player、播放详情和 MPRIS 状态一致 |
| UI-05 | 登录动作、密码输入和取消 | UI 只看到 AuthActionView 和结果，SecretHandle 不进入 ViewState |
| UI-06 | 插件安装、停用、回滚和签名错误 | 显示阶段、进度和可操作错误，不阻塞本地播放 |
| UI-07 | 键盘导航和焦点恢复 | 所有主要操作可用键盘完成，弹层关闭后焦点回到来源控件 |
| UI-08 | 浅色、深色、高对比和字体缩放 | 状态仍可辨识，控件不裁剪，焦点环可见 |
| UI-09 | MPRIS 与 UI 同时控制播放 | 命令入口统一，快照 revision 和位置保持一致 |
| UI-10 | Provider 部分失败和网络慢 | 显示阶段和部分结果，保留可用来源和重试入口 |
