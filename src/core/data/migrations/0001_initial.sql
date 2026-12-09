CREATE TABLE schema_meta (
    key TEXT NOT NULL PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE schema_migrations (
    version INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    checksum TEXT NOT NULL,
    applied_at INTEGER NOT NULL,
    app_version TEXT NOT NULL
);

CREATE TABLE settings (
    key TEXT NOT NULL PRIMARY KEY,
    value_json TEXT NOT NULL,
    revision INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE TABLE accounts (
    account_id TEXT NOT NULL PRIMARY KEY,
    provider_id TEXT NOT NULL,
    provider_account_key TEXT,
    display_name TEXT,
    profile_json TEXT NOT NULL,
    auth_state TEXT NOT NULL,
    auth_epoch INTEGER NOT NULL,
    credential_ref TEXT,
    permissions_json TEXT NOT NULL,
    is_default INTEGER NOT NULL CHECK (is_default IN (0, 1)),
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE UNIQUE INDEX accounts_provider_account_uq ON accounts(provider_id, account_id);

CREATE UNIQUE INDEX accounts_provider_key_uq
ON accounts(provider_id, provider_account_key)
WHERE provider_account_key IS NOT NULL;

CREATE UNIQUE INDEX accounts_default_uq
ON accounts(provider_id)
WHERE is_default = 1;

CREATE TABLE tracks (
    track_id TEXT NOT NULL PRIMARY KEY,
    title TEXT NOT NULL,
    duration_ms INTEGER,
    isrc TEXT,
    album_title TEXT,
    album_external_id TEXT,
    cover_art_ref TEXT,
    lyrics_ref TEXT,
    version_json TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE TABLE track_artists (
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    artist_index INTEGER NOT NULL,
    display_name TEXT NOT NULL,
    external_id TEXT,
    PRIMARY KEY (track_id, artist_index)
);

CREATE TABLE track_sources (
    source_id TEXT NOT NULL PRIMARY KEY,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    provider_id TEXT NOT NULL,
    account_id TEXT,
    stable_id TEXT NOT NULL,
    quality_json TEXT NOT NULL,
    match_json TEXT NOT NULL,
    capabilities_json TEXT NOT NULL,
    availability TEXT NOT NULL,
    revision INTEGER NOT NULL,
    updated_at INTEGER NOT NULL,
    FOREIGN KEY (provider_id, account_id) REFERENCES accounts(provider_id, account_id) ON DELETE CASCADE
);

CREATE UNIQUE INDEX track_sources_public_uq
ON track_sources(provider_id, stable_id)
WHERE account_id IS NULL;

CREATE UNIQUE INDEX track_sources_private_uq
ON track_sources(provider_id, account_id, stable_id)
WHERE account_id IS NOT NULL;

CREATE TABLE queue_items (
    item_id TEXT NOT NULL PRIMARY KEY,
    queue_id TEXT NOT NULL REFERENCES queue_state(queue_id) ON DELETE CASCADE,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE RESTRICT,
    selected_source_id TEXT REFERENCES track_sources(source_id) ON DELETE SET NULL,
    origin TEXT NOT NULL,
    position INTEGER NOT NULL,
    shuffle_rank INTEGER,
    unavailable INTEGER NOT NULL DEFAULT 0 CHECK (unavailable IN (0, 1)),
    last_error_json TEXT,
    added_at INTEGER NOT NULL,
    UNIQUE (queue_id, position)
);

CREATE UNIQUE INDEX queue_items_shuffle_uq
ON queue_items(queue_id, shuffle_rank)
WHERE shuffle_rank IS NOT NULL;

CREATE TABLE queue_state (
    queue_id TEXT NOT NULL PRIMARY KEY,
    revision INTEGER NOT NULL DEFAULT 0 CHECK (typeof(revision) = 'integer' AND revision >= 0),
    current_item_id TEXT REFERENCES queue_items(item_id) ON DELETE SET NULL,
    repeat_mode TEXT NOT NULL,
    shuffle INTEGER NOT NULL CHECK (shuffle IN (0, 1)),
    volume REAL NOT NULL CHECK (volume >= 0.0 AND volume <= 1.0),
    muted INTEGER NOT NULL CHECK (muted IN (0, 1)),
    last_nonzero_volume REAL NOT NULL DEFAULT 0.5
        CHECK (last_nonzero_volume > 0.0 AND last_nonzero_volume <= 1.0),
    updated_at INTEGER NOT NULL,
    UNIQUE (queue_id, current_item_id)
);

CREATE TABLE queue_resume_checkpoint (
    queue_id TEXT NOT NULL PRIMARY KEY,
    item_id TEXT NOT NULL REFERENCES queue_items(item_id) ON DELETE CASCADE,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE CASCADE,
    source_id TEXT NOT NULL REFERENCES track_sources(source_id) ON DELETE CASCADE,
    variant_id TEXT,
    media_version_id TEXT NOT NULL,
    extent TEXT NOT NULL CHECK (extent IN ('full', 'preview')),
    preview_end_ms INTEGER,
    position_ms INTEGER NOT NULL CHECK (typeof(position_ms) = 'integer' AND position_ms BETWEEN 1 AND 4294967295),
    CHECK ((extent = 'full' AND preview_end_ms IS NULL) OR
           (extent = 'preview' AND typeof(preview_end_ms) = 'integer' AND preview_end_ms BETWEEN position_ms AND 4294967295)),
    FOREIGN KEY (queue_id, item_id) REFERENCES queue_state(queue_id, current_item_id) ON DELETE CASCADE
);

CREATE TABLE favorites (
    track_id TEXT NOT NULL PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE TABLE play_history (
    history_id TEXT NOT NULL PRIMARY KEY,
    track_id TEXT NOT NULL REFERENCES tracks(track_id) ON DELETE RESTRICT,
    source_id TEXT REFERENCES track_sources(source_id) ON DELETE SET NULL,
    started_at INTEGER NOT NULL,
    ended_at INTEGER,
    listened_ms INTEGER NOT NULL,
    completion REAL NOT NULL,
    result TEXT NOT NULL
);

CREATE INDEX play_history_started_idx ON play_history(started_at DESC);

CREATE TABLE search_history (
    query_norm TEXT NOT NULL PRIMARY KEY,
    query TEXT NOT NULL,
    last_used_at INTEGER NOT NULL,
    use_count INTEGER NOT NULL DEFAULT 1
);

CREATE INDEX search_history_recent_idx ON search_history(last_used_at DESC);

CREATE TABLE lyrics_offsets (
    track_id TEXT NOT NULL PRIMARY KEY REFERENCES tracks(track_id) ON DELETE CASCADE,
    offset_ms INTEGER NOT NULL CHECK (typeof(offset_ms) = 'integer' AND offset_ms BETWEEN -10000 AND 10000),
    updated_at INTEGER NOT NULL
);

CREATE TABLE local_assets (
    asset_id TEXT NOT NULL PRIMARY KEY,
    provider_id TEXT NOT NULL,
    display_name TEXT NOT NULL,
    path_hint TEXT NOT NULL,
    device_id TEXT,
    inode TEXT,
    file_size INTEGER,
    modified_ns INTEGER,
    content_fingerprint TEXT,
    media_identity_json TEXT NOT NULL,
    authorization_state TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL
);

CREATE TABLE plugins (
    plugin_id TEXT NOT NULL PRIMARY KEY,
    pinned_signer_public_key BLOB NOT NULL
        CHECK (typeof(pinned_signer_public_key) = 'blob' AND length(pinned_signer_public_key) = 32),
    active_version TEXT,
    previous_version TEXT,
    state TEXT NOT NULL,
    package_digest TEXT,
    signer_key_id TEXT,
    manifest_json TEXT NOT NULL,
    installed_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL,
    FOREIGN KEY (plugin_id, active_version)
        REFERENCES plugin_versions(plugin_id, version) DEFERRABLE INITIALLY DEFERRED,
    FOREIGN KEY (plugin_id, previous_version)
        REFERENCES plugin_versions(plugin_id, version) DEFERRABLE INITIALLY DEFERRED
);

CREATE TABLE plugin_versions (
    plugin_id TEXT NOT NULL REFERENCES plugins(plugin_id) ON DELETE CASCADE,
    version TEXT NOT NULL,
    package_path TEXT NOT NULL,
    package_digest TEXT NOT NULL,
    signer_key_id TEXT NOT NULL,
    signer_public_key_fingerprint TEXT NOT NULL,
    trust_state TEXT NOT NULL CHECK (trust_state IN ('Trusted', 'UntrustedSigner')),
    source_confirmed_at INTEGER,
    manifest_json TEXT NOT NULL,
    health_state TEXT NOT NULL,
    installed_at INTEGER NOT NULL,
    PRIMARY KEY (plugin_id, version)
);

CREATE TABLE plugin_storage (
    plugin_id TEXT NOT NULL REFERENCES plugins(plugin_id) ON DELETE CASCADE,
    storage_version TEXT NOT NULL,
    key TEXT NOT NULL,
    value_blob BLOB NOT NULL CHECK (typeof(value_blob) = 'blob'),
    value_size INTEGER NOT NULL CHECK (
        value_size = length(value_blob) AND value_size <= 262144
    ),
    updated_at INTEGER NOT NULL,
    PRIMARY KEY (plugin_id, storage_version, key)
);

CREATE TABLE cache_entries (
    cache_key TEXT NOT NULL PRIMARY KEY,
    partition TEXT NOT NULL,
    provider_id TEXT,
    account_id TEXT,
    auth_epoch INTEGER,
    purpose TEXT NOT NULL,
    body_path TEXT,
    body_digest TEXT,
    content_type TEXT,
    expires_at INTEGER,
    size_bytes INTEGER NOT NULL,
    created_at INTEGER NOT NULL,
    last_accessed_at INTEGER NOT NULL
);

CREATE TABLE diagnostic_index (
    diagnostic_id TEXT NOT NULL PRIMARY KEY,
    kind TEXT NOT NULL,
    path TEXT NOT NULL,
    created_at INTEGER NOT NULL,
    expires_at INTEGER,
    size_bytes INTEGER NOT NULL
);

CREATE INDEX track_sources_track_idx ON track_sources(track_id);
CREATE INDEX track_sources_provider_idx ON track_sources(provider_id, availability);
CREATE INDEX favorites_created_idx ON favorites(created_at DESC);
CREATE INDEX play_history_track_idx ON play_history(track_id, started_at DESC);
CREATE INDEX local_assets_state_idx ON local_assets(authorization_state, updated_at DESC);
CREATE INDEX plugin_versions_health_idx ON plugin_versions(plugin_id, health_state);
CREATE INDEX cache_entries_expiry_idx ON cache_entries(partition, expires_at);
CREATE INDEX cache_entries_lru_idx ON cache_entries(partition, last_accessed_at);
CREATE INDEX cache_entries_account_idx ON cache_entries(provider_id, account_id, auth_epoch);
CREATE INDEX diagnostic_index_expiry_idx ON diagnostic_index(expires_at);
