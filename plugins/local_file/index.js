export default {
  /** 启动钩子。宿主按每次调用绑定授权上下文，初始化阶段无需缓存引用。 */
  initialize(ctx) {
    ctx.logger?.info("provider.initialized");
  },

  /** 用本次调用的资产引用导入曲目，只返回稳定标识和显示标题。 */
  async importLocal(ctx, { assetRef }) {
    const result = await ctx.localMedia.describe(assetRef);
    if (!result.ok) {
      return result;
    }

    const { asset, displayName } = result.value;
    ctx.logger?.info("local_media.imported");
    return { ok: true, value: { stableId: asset, title: displayName } };
  },

  /** 为当前播放尝试申请短期引用，后续开流和授权复核由宿主处理。 */
  async resolvePlayback(ctx, { assetRef }) {
    const result = await ctx.localMedia.createPlaybackRef(assetRef);
    if (!result.ok) {
      return result;
    }

    ctx.logger?.info("local_media.playback_resolved");
    return { ok: true, value: { kind: "local", playbackRef: result.value } };
  },

  /** The host owns the lyrics; this only returns the current call's receipt. */
  async getLyrics(ctx, { assetRef }) {
    return ctx.localMedia.getLyrics(assetRef);
  },

  /** The host binds one page to this operation and keeps the results until the receipt returns. */
  async search(ctx, { queryRef }) {
    return ctx.localMedia.query(queryRef);
  },

  dispose(ctx) {
    ctx.logger?.info("provider.disposed");
  },
};
