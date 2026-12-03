/* Comicat core C ABI (rust/ crate `yomi-core`, a staticlib). Fixed contract, see DESIGN.md section 4.
 *
 * Commands and results are UTF-8 JSON. Every result is {"ok":true,"data":...} or
 * {"ok":false,"error":"<readable Chinese message>"}. Every returned char* is malloc'd by the core:
 * free it with yomi_free. The core links libcurl and libxml2 and needs the C++ host layer
 * (src/host/host.cpp) for threads, files and the clock.
 */
#ifndef YOMI_CORE_H
#define YOMI_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sets the data folder (NULL or "": sdmc:/switch/Comicat on Switch, $COMICAT_HOME or
 * ~/.comicat on desktop), the CA bundle for HTTPS (NULL: the platform default; on the Switch
 * certificate checks are skipped without one), loads the stores and resumes unfinished
 * downloads. Call once, before anything else. */
void yomi_init(const char *data_dir, const char *cacert_path_or_null);

/* Async command: runs on a core pool, returns an id > 0. */
uint64_t yomi_request(const char *json_cmd);

/* NULL while the request is pending; else the result JSON (the caller frees it) and the id is
 * spent. */
char *yomi_poll(uint64_t id);

/* Drops the result of a request; in-flight HTTP of `image` requests aborts. */
void yomi_cancel(uint64_t id);

/* Sync command, for cheap local commands only (no network). */
char *yomi_call(const char *json_cmd);

void yomi_free(char *s);

/*
 * Async commands (yomi_request): {"cmd":..., ...}
 *   popular           source, page                         -> MangaPage
 *   latest            source, page                         -> MangaPage
 *   search            source, page, query, filters{}       -> MangaPage
 *   search_all        query                                -> [{source,name,ok,error?,items}]
 *   plugin_available                                       -> [{id,name,version,nsfw,installed}] (repository)
 *   plugin_install    id                                   -> plugin info (downloads, checks SHA-256)
 *   details           source, url                          -> {details, chapters, read:[url],
 *                                                              downloaded:[url], history?}
 *   pages             source, chapter_url                  -> {pages:[{index,url}], offline}
 *   image             source, url                          -> {path}  (file:// urls: local path)
 *   library_refresh                                        -> [{source,url,unwatched,error?}]
 *   library_updates                                        -> [{source,url,unwatched}] (unwatched > 0 only)
 *   download_enqueue  source, manga{url,title,cover},
 *                     chapters:[{url,name}]                -> {queued:n}
 *   download_delete_manga  source, manga_url               -> {deleted:n}  (all records of the manga
 *                     in any state + its folder; may wait for running jobs, so prefer yomi_request)
 *
 * Sync commands (yomi_call):
 *   sources           -> [{id,name,nsfw,enabled,filters:[FilterDef]}] (installed plugins; 18+ ones
 *                     only with show_nsfw)
 *   plugin_installed | plugin_reload -> {plugins:[{id,name,version,nsfw,has_settings}], errors:[{file,error}]}
 *   plugin_repo -> {url};  plugin_repo_set(url) -> {url}
 *   plugin_uninstall(id) -> plugin_installed;  plugin_settings(id) -> [{key,title,kind,hint,default,value}]
 *   plugin_setting_set(id,key,value) -> plugin_settings
 *   library_list | library_add(manga{source,url,title,cover}) | library_remove(source,url)
 *                     -> [LibraryEntry];  library_contains(source,url) -> bool
 *   history_list | history_save(entry) | history_remove(source,url) -> [HistoryEntry]
 *   mark_read         source, manga_url, chapter_urls[], read:bool
 *   settings_get | settings_set(partial settings, as "settings":{...} or flat) -> settings
 *   download_list     -> [{id,source,manga_url,chapter_url,manga_title,chapter_name,state,done,total,error?,...}]
 *   download_pause | download_resume | download_delete  id
 *   cache_clear       -> {freed_bytes};   cache_size -> {bytes}
 *   version           -> {core}
 */

#ifdef __cplusplus
}
#endif
#endif
