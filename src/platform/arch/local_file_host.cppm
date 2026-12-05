export module ToneFerry.Platform.Arch.LocalFileHost;

import std;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::arch {

/**
 * @brief Opens authorized regular files as owned byte streams.
 * zh_CN: 路径须为明确选中的绝对路径，要求系统提供 openat2 和 /proc/self/fd。
 * zh_CN: 授权仅在宿主实例存活期间有效。流由单一读者读取和定位，可从其他线程取消。
 */
[[nodiscard]] std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host();

} /* namespace tone_ferry::platform::arch */
