export default {
  /** 启动钩子。宿主按每次调用绑定授权上下文，初始化阶段无需缓存引用。 */
  initialize() {},

  /** 用本次调用的资产引用导入曲目，只返回稳定标识和显示标题。 */
  async importLocal(ctx, { assetRef }) {
    const result = await ctx.host.localMedia.describe(assetRef);
    if (!result.ok) {
      return result;
    }

    const { asset, displayName } = result.value;
    return { ok: true, value: { stableId: asset, title: displayName } };
  },

  /** 为当前播放尝试申请短期引用，后续开流和授权复核由宿主处理。 */
  async resolvePlayback(ctx, { assetRef }) {
    const result = await ctx.host.localMedia.createPlaybackRef(assetRef);
    if (!result.ok) {
      return result;
    }

    return { ok: true, value: { kind: "local", playbackRef: result.value } };
  },
};
