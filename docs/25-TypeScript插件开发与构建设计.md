# TypeScript 插件开发与构建设计

**版本：** V1.4 Arch Linux 基线补充  
**模块顺序：** 09 号模块  
**依赖：** 06、19、24  
**目标：** 支持使用 TypeScript 开发 Native JS Provider，同时保持 QuickJS 运行时、Host API 和插件安全边界不变。

## 1. 支持结论

ToneFerry 支持 TypeScript 插件。

TypeScript 只参与开发和构建流程。播放器运行时加载编译后的 JavaScript，QuickJS 不内置 TypeScript 编译器，也不提供 Node.js、Bun、DOM 或任意文件系统 API。

```text
TypeScript source
  → typecheck
  → transpile to JavaScript
  → contract test
  → package and sign
  → QuickJS loads JavaScript artifact
```

## 2. 冻结决策

| 主题 | 决策 |
|---|---|
| 运行时 | QuickJS 只执行编译后的 JavaScript |
| TypeScript 版本 | 由插件 SDK 和构建环境锁定，Manifest 记录类型定义版本 |
| 目标语法 | ES2020 模块和语法子集，按 QuickJS Runtime 能力校验 |
| 类型检查 | `strict` 模式，构建阶段失败即不能打包 |
| Host API 类型 | 由官方 `@toneferry/plugin-sdk` 提供 `.d.ts` |
| Node 依赖 | 只允许出现在开发和 CI 构建工具中，不能进入插件包和播放器运行时 |
| 产物 | Manifest 的 entry 指向 `dist/index.js`，auth 入口指向 `dist/auth.js` |
| 签名 | 签名覆盖 Manifest、编译后的 JavaScript 和资源文件 |
| 源码 | 生产包可以不包含 TypeScript 源码。审查包可以额外包含 source 目录 |
| 调试 | Source map 只用于开发构建，生产包默认不包含完整 source map |

## 3. 插件目录

推荐的 TypeScript 插件源码结构如下：

```text
example.provider/
├── package.json
├── tsconfig.json
├── src/
│   ├── index.ts
│   ├── auth.ts
│   ├── api.ts
│   └── normalize.ts
├── resources/
├── tests/
└── dist/
    ├── index.js
    └── auth.js
```

`.toneplugin` 发布包使用 19 规定的结构：

```text
example.provider.toneplugin
├── manifest.json
├── dist/index.js
├── dist/auth.js          # 可选
├── resources/            # 可选
└── signature.json
```

`src/`、`tests/` 和 `.map` 文件是否进入发布包由发布配置决定。播放器只加载 Manifest 指向的 `dist` 产物。

## 4. 官方 SDK 类型

插件通过 SDK 获取 Host API 和 Provider DTO 的类型：

```ts
import type {
  ProviderContext,
  SearchRequest,
  ProviderSearchResult,
  StreamRequestDraft,
} from "@toneferry/plugin-sdk";

export default {
  async initialize(ctx: ProviderContext): Promise<void> {
    ctx.logger.info("provider.initialized");
  },

  async search(
    ctx: ProviderContext,
    request: SearchRequest,
  ): Promise<ProviderSearchResult> {
    const response = await ctx.http.request({
      method: "GET",
      url: "https://api.example.com/search",
      query: { q: request.query },
      response: { type: "json", maxBytes: 1_048_576 },
    });
    return normalizeSearch(response.value);
  },

  async resolvePlayback(
    ctx: ProviderContext,
    request: ResolvePlaybackRequest,
  ): Promise<StreamRequestDraft> {
    return resolveStream(ctx, request);
  },
};
```

SDK 类型只提供编译期检查。运行时仍由 ProviderHost 对权限、参数、域名、大小、取消和 deadline 进行重新验证。

## 5. tsconfig 约束

```json
{
  "compilerOptions": {
    "target": "ES2020",
    "module": "ES2020",
    "moduleResolution": "Bundler",
    "strict": true,
    "noEmitOnError": true,
    "noImplicitOverride": true,
    "noUncheckedIndexedAccess": true,
    "exactOptionalPropertyTypes": true,
    "lib": ["ES2020"],
    "types": ["@toneferry/plugin-sdk"],
    "outDir": "dist",
    "sourceMap": true
  },
  "include": ["src/**/*.ts"],
  "exclude": ["node_modules", "dist", "tests/fixtures"]
}
```

`DOM`、`Node` 和浏览器类型默认不加入编译环境。插件如果使用这些类型，构建必须失败。

## 6. 构建流程

```text
锁定 package-lock/pnpm-lock
  → 安装 TypeScript 和 SDK
  → tsc --noEmit
  → tsc --project tsconfig.json
  → 静态扫描 dist
  → Provider 契约测试
  → 模拟 HTTP、账号、存储和资源超限测试
  → 生成 Manifest 文件摘要
  → 打包 toneplugin
  → Ed25519 签名
```

开发工具可以使用 Node.js、包管理器和 TypeScript 编译器。它们只存在于插件开发环境和 CI 环境，不能作为 ToneFerry 播放器运行时依赖，也不能被打入插件包。

### 6.1 产物检查

打包前检查以下内容：

- `dist/index.js` 和 `dist/auth.js` 语法符合 Runtime 目标。
- 产物不包含 `require`、`process`、`fs`、`child_process`、Node 内置模块和 DOM 全局对象。
- 产物不包含未声明的动态 import。
- 产物大小和文件数量符合 19 的安装限制。
- Manifest entry、authEntry 和实际文件一致。
- TypeScript 类型检查、契约测试和安全扫描全部通过。

## 7. Manifest 扩展

```json
{
  "manifestVersion": 1,
  "id": "example.provider",
  "version": "1.0.0",
  "runtime": {
    "name": "quickjs-ng",
    "version": "1"
  },
  "api": {
    "host": "1.0",
    "provider": "1.0",
    "auth": "1.0"
  },
  "language": "typescript",
  "typeDefinitions": "toneferry-plugin-sdk-1",
  "entry": "dist/index.js",
  "authEntry": "dist/auth.js",
  "capabilities": ["search", "playback"]
}
```

`language` 和 `typeDefinitions` 是构建和审查信息。播放器只根据 Runtime、Host API、Provider API、Manifest、权限和签名校验包，不依赖 TypeScript 类型信息执行插件。

## 8. JavaScript 插件迁移

现有 JavaScript 插件可以继续使用 Native JS API。迁移到 TypeScript 时：

1. 保留 `manifest.id`、Provider 稳定 ID 和私有存储键。
2. 把 `index.js` 和 `auth.js` 移到 `src` 并改为 `.ts`。
3. 引入 `@toneferry/plugin-sdk` 类型。
4. 补齐未知字段、异常和 `undefined` 的处理。
5. 通过同一套 Provider 契约测试。
6. 编译到 `dist` 后重新签名发布。

迁移不改变 Provider 的外部稳定 ID，不自动迁移平台账号和凭证。插件存储迁移继续遵循 19 的版本迁移规则。

## 9. 运行时限制

TypeScript 编译不会扩大 Host API 权限。以下能力仍由 Runtime 和 ProviderHost 拒绝：

- 文件系统、进程、任意 socket 和动态库
- Node.js、Bun、DOM 和浏览器存储
- 未声明域名和任意代理
- 原始 Token、Cookie、SecretHandle 和认证响应
- 直接打开远程音频和绕过 `streamRef`
- 无限计时器、未绑定的 Promise 和超过资源配额的计算

## 10. 测试

| ID | 场景 | 必须观察到 |
|---|---|---|
| TS-01 | TypeScript 类型错误、缺失字段和错误 Host API 调用 | `tsc` 阶段失败，不能生成可发布包 |
| TS-02 | 引入 DOM、Node 或 Bun 类型 | 编译环境拒绝，插件包不生成 |
| TS-03 | 生成 ES2020 产物并在 QuickJS 加载 | 入口加载、Provider 注册和 dispose 正常 |
| TS-04 | 产物包含动态 import、require 或未声明全局 | 静态扫描失败 |
| TS-05 | TS 插件调用 HTTP、Storage、Account 和 localMedia | 运行时权限和资源检查仍然生效 |
| TS-06 | TypeScript 插件升级和私有存储迁移 | Provider ID、账号引用和存储迁移规则保持一致 |
| TS-07 | 生产包和审查包构建 | 生产包不包含完整源码和敏感 source map，签名摘要一致 |
