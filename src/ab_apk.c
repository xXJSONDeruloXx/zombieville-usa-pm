/* ab_apk.c — APK index and asset extraction for the Zombieville Unity port.
 *
 * The APK stays the source of truth for the native libraries and game assets.
 * Unity's older filesystem paths still need ordinary files, so the assets
 * tree is materialized once beside the launcher on first boot. The owner APK's
 * old managed menu script also needs the checked-in compatibility assembly;
 * that override is copied after extraction and is kept separate from owner
 * data.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "ab_port.h"

typedef struct ZEntry {
  const char *name; /* aponta pro bloco de nomes */
  uint32_t name_len;
  uint32_t comp_size;
  uint32_t uncomp_size;
  uint32_t local_off;
  uint16_t method;
} ZEntry;

static int g_fd = -1;
static const unsigned char *g_map;
static size_t g_map_size;
static ZEntry *g_entries;
static size_t g_entry_count;
static char *g_names;
static ZEntry **g_hash;
static size_t g_hash_size;
static int write_asset(const char *root, const char *name);

static uint16_t rd16(const unsigned char *p) {
  return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint32_t name_hash(const char *s, size_t n) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) {
    h ^= (unsigned char)s[i];
    h *= 16777619u;
  }
  return h;
}

static void hash_insert(ZEntry *entry) {
  uint32_t h = name_hash(entry->name, entry->name_len);
  for (size_t i = 0; i < g_hash_size; i++) {
    size_t slot = (h + i) & (g_hash_size - 1);
    if (!g_hash[slot]) {
      g_hash[slot] = entry;
      return;
    }
  }
}

static ZEntry *hash_find(const char *name, size_t len) {
  uint32_t h;
  if (!g_hash)
    return NULL;
  h = name_hash(name, len);
  for (size_t i = 0; i < g_hash_size; i++) {
    size_t slot = (h + i) & (g_hash_size - 1);
    ZEntry *e = g_hash[slot];
    if (!e)
      return NULL;
    if (e->name_len == len && memcmp(e->name, name, len) == 0)
      return e;
  }
  return NULL;
}

int ab_apk_open(const char *path) {
  struct stat st;
  const unsigned char *eocd = NULL;
  uint32_t cd_off, cd_size;
  uint64_t entries;
  const unsigned char *p;
  size_t names_bytes = 0;
  char *names_cursor;

  g_fd = open(path, O_RDONLY);
  if (g_fd < 0) {
    ab_log("[apk] open falhou: %s", path);
    return -1;
  }
  if (fstat(g_fd, &st) != 0 || st.st_size < 22) {
    ab_log("[apk] fstat falhou");
    return -1;
  }
  g_map_size = (size_t)st.st_size;
  g_map = mmap(NULL, g_map_size, PROT_READ, MAP_PRIVATE, g_fd, 0);
  if (g_map == MAP_FAILED) {
    ab_log("[apk] mmap falhou");
    g_map = NULL;
    return -1;
  }

  /* EOCD: assinatura 0x06054b50 nos últimos 64 KiB + 22 B */
  {
    size_t max_back = g_map_size < 65557 ? g_map_size : 65557;
    for (size_t back = 22; back <= max_back; back++) {
      const unsigned char *cand = g_map + g_map_size - back;
      if (rd32(cand) == 0x06054b50u) {
        eocd = cand;
        break;
      }
    }
  }
  if (!eocd) {
    ab_log("[apk] EOCD nao encontrado");
    return -1;
  }
  entries = rd16(eocd + 10);
  cd_size = rd32(eocd + 12);
  cd_off = rd32(eocd + 16);
  if ((uint64_t)cd_off + cd_size > g_map_size) {
    ab_log("[apk] central directory fora do arquivo");
    return -1;
  }

  /* passo 1: medir os nomes */
  p = g_map + cd_off;
  for (uint64_t i = 0; i < entries; i++) {
    if (p + 46 > g_map + cd_off + cd_size || rd32(p) != 0x02014b50u)
      break;
    names_bytes += (size_t)rd16(p + 28) + 1;
    p += 46 + rd16(p + 28) + rd16(p + 30) + rd16(p + 32);
  }
  g_entries = calloc(entries ? entries : 1, sizeof(ZEntry));
  g_names = malloc(names_bytes ? names_bytes : 1);
  if (!g_entries || !g_names) {
    ab_log("[apk] sem memoria para o indice");
    return -1;
  }
  names_cursor = g_names;

  /* passo 2: preencher */
  p = g_map + cd_off;
  for (uint64_t i = 0; i < entries; i++) {
    uint16_t nlen, xlen, clen;
    if (p + 46 > g_map + cd_off + cd_size || rd32(p) != 0x02014b50u)
      break;
    nlen = rd16(p + 28);
    xlen = rd16(p + 30);
    clen = rd16(p + 32);
    ZEntry *e = &g_entries[g_entry_count];
    e->method = rd16(p + 10);
    e->comp_size = rd32(p + 20);
    e->uncomp_size = rd32(p + 24);
    e->local_off = rd32(p + 42);
    memcpy(names_cursor, p + 46, nlen);
    names_cursor[nlen] = 0;
    e->name = names_cursor;
    e->name_len = nlen;
    names_cursor += nlen + 1;
    g_entry_count++;
    p += 46 + nlen + xlen + clen;
  }

  g_hash_size = 1;
  while (g_hash_size < g_entry_count * 2)
    g_hash_size <<= 1;
  g_hash = calloc(g_hash_size, sizeof(ZEntry *));
  if (!g_hash) {
    ab_log("[apk] sem memoria para o hash");
    return -1;
  }
  for (size_t i = 0; i < g_entry_count; i++)
    hash_insert(&g_entries[i]);

  ab_log("[apk] %s: %zu entradas, %zu bytes mapeados", path, g_entry_count,
         g_map_size);
  return 0;
}

void ab_apk_close(void) {
  if (g_map)
    munmap((void *)g_map, g_map_size);
  if (g_fd >= 0)
    close(g_fd);
  free(g_entries);
  free(g_names);
  free(g_hash);
  g_map = NULL;
  g_fd = -1;
  g_entries = NULL;
  g_names = NULL;
  g_hash = NULL;
  g_entry_count = 0;
}

/* Início dos dados da entrada, pulando o local file header. */
static const unsigned char *entry_data(const ZEntry *e) {
  const unsigned char *lh = g_map + e->local_off;
  if (e->local_off + 30 > g_map_size || rd32(lh) != 0x04034b50u)
    return NULL;
  const unsigned char *data = lh + 30 + rd16(lh + 26) + rd16(lh + 28);
  if ((size_t)(data - g_map) + e->comp_size > g_map_size)
    return NULL;
  return data;
}

/* Normaliza "a//b" e "./b" — a engine concatena raiz + caminho e às vezes o
 * caminho pedido já começa com '/', produzindo barra dupla. */
static size_t normalize_into(char *out, size_t out_size, const char *prefix,
                             const char *name) {
  size_t len = 0;
  for (const char *s = prefix; *s && len + 1 < out_size; s++)
    out[len++] = *s;
  for (const char *s = name; *s && len + 1 < out_size; s++) {
    if (*s == '/' && len > 0 && out[len - 1] == '/')
      continue;
    out[len++] = *s;
  }
  out[len] = 0;
  return len;
}

static ZEntry *lookup_asset(const char *name) {
  char full[1024];
  size_t len;
  ZEntry *entry;
  if (!name)
    return NULL;
  while (*name == '.' && name[1] == '/')
    name += 2;
  len = normalize_into(full, sizeof(full), "assets/", name);
  if (len == 0 || len + 1 >= sizeof(full))
    return NULL;
  entry = hash_find(full, len);
  if (entry)
    return entry;
  return NULL;
}

int ab_apk_has(const char *name) { return lookup_asset(name) != NULL; }

static int safe_asset_name(const char *name) {
  const char *part = name;
  if (!name || !name[0] || name[0] == '/')
    return 0;
  for (;;) {
    const char *slash = strchr(part, '/');
    size_t length = slash ? (size_t)(slash - part) : strlen(part);
    if (length == 0 || (length == 2 && memcmp(part, "..", 2) == 0))
      return 0;
    if (!slash)
      return 1;
    part = slash + 1;
  }
}

static int make_parent_dirs(const char *path) {
  char buffer[2048];
  size_t length = strlen(path);
  if (length >= sizeof(buffer))
    return -1;
  memcpy(buffer, path, length + 1);
  for (char *cursor = buffer + 1; *cursor; cursor++) {
    if (*cursor != '/')
      continue;
    *cursor = 0;
    if (mkdir(buffer, 0755) != 0 && errno != EEXIST)
      return -1;
    *cursor = '/';
  }
  return 0;
}

static int split_asset_name(const char *relative, char *base,
                            size_t base_size, unsigned *part) {
  const char *suffix = relative ? strrchr(relative, '.') : NULL;
  const char *digits;
  char *end;
  unsigned long value;
  size_t base_length;
  if (!suffix || strncmp(suffix, ".split", 6) != 0)
    return 0;
  digits = suffix + 6;
  if (!digits[0] || digits[0] < '0' || digits[0] > '9')
    return 0;
  value = strtoul(digits, &end, 10);
  if (*end || value > UINT32_MAX)
    return 0;
  base_length = (size_t)(suffix - relative);
  if (base_length == 0 || base_length + 1 > base_size)
    return 0;
  memcpy(base, relative, base_length);
  base[base_length] = 0;
  if (part)
    *part = (unsigned)value;
  return 1;
}

static int write_asset(const char *root, const char *name) {
  const char *relative;
  const void *data;
  size_t size;
  int owned;
  char path[2048];
  int fd;
  if (strncmp(name, "assets/", 7) != 0)
    return 0;
  relative = name + 7;
  if (!relative[0] || relative[strlen(relative) - 1] == '/')
    return 0;
  if (!safe_asset_name(relative) ||
      snprintf(path, sizeof(path), "%s/assets/%s", root, relative) >=
          (int)sizeof(path))
    return -1;
  if (make_parent_dirs(path) != 0)
    return -1;
  data = ab_apk_asset(relative, &size, &owned);
  if (!data)
    return -1;
  fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    if (owned)
      free((void *)data);
    return -1;
  }
  for (size_t written = 0; written < size;) {
    ssize_t result = write(fd, (const unsigned char *)data + written,
                           size - written);
    if (result <= 0) {
      close(fd);
      if (owned)
        free((void *)data);
      return -1;
    }
    written += (size_t)result;
  }
  close(fd);
  if (owned)
    free((void *)data);
  return 0;
}

static int write_split_asset(const char *root, const char *name) {
  const char *relative;
  char base[2048];
  char output[2048];
  char part_name[2048];
  unsigned first_part;
  int fd;
  size_t total_size = 0;
  unsigned parts = 0;

  if (!name || strncmp(name, "assets/", 7) != 0)
    return 0;
  relative = name + 7;
  if (!split_asset_name(relative, base, sizeof(base), &first_part) ||
      first_part != 0 || ab_apk_has(base))
    return 0;
  if (!safe_asset_name(base) ||
      snprintf(output, sizeof(output), "%s/assets/%s", root, base) >=
          (int)sizeof(output) ||
      make_parent_dirs(output) != 0)
    return -1;
  if (access(output, R_OK) == 0)
    return 0;
  fd = open(output, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0)
    return -1;
  for (unsigned part = 0;; part++) {
    const void *data;
    size_t size;
    int owned;
    if (snprintf(part_name, sizeof(part_name), "%s.split%u", base, part) >=
        (int)sizeof(part_name)) {
      close(fd);
      return -1;
    }
    data = ab_apk_asset(part_name, &size, &owned);
    if (!data) {
      if (part == 0) {
        close(fd);
        return -1;
      }
      break;
    }
    for (size_t written = 0; written < size;) {
      ssize_t result = write(fd, (const unsigned char *)data + written,
                             size - written);
      if (result <= 0) {
        close(fd);
        if (owned)
          free((void *)data);
        return -1;
      }
      written += (size_t)result;
    }
    total_size += size;
    parts++;
    if (owned)
      free((void *)data);
  }
  close(fd);
  ab_log("[apk] joined %s from %u split assets (%zu bytes)", base, parts,
         total_size);
  return 0;
}

static int copy_managed_override(const char *root) {
  char source[2048];
  char target[2048];
  unsigned char buffer[65536];
  ssize_t count;
  int source_fd;
  int target_fd;

  if (!root ||
      snprintf(source, sizeof(source), "%s/managed/Assembly-UnityScript.dll",
               root) >= (int)sizeof(source) ||
      snprintf(target, sizeof(target),
               "%s/assets/bin/Data/Managed/Assembly-UnityScript.dll", root) >=
          (int)sizeof(target))
    return -1;

  source_fd = open(source, O_RDONLY);
  if (source_fd < 0) {
    if (errno == ENOENT)
      return 0;
    ab_log("[apk] managed compatibility assembly open failed: %s", source);
    return -1;
  }
  if (make_parent_dirs(target) != 0) {
    close(source_fd);
    return -1;
  }
  target_fd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (target_fd < 0) {
    close(source_fd);
    ab_log("[apk] managed compatibility assembly create failed: %s", target);
    return -1;
  }
  while ((count = read(source_fd, buffer, sizeof(buffer))) > 0) {
    ssize_t written = 0;
    while (written < count) {
      ssize_t result = write(target_fd, buffer + written,
                             (size_t)(count - written));
      if (result <= 0) {
        close(source_fd);
        close(target_fd);
        return -1;
      }
      written += result;
    }
  }
  close(source_fd);
  close(target_fd);
  if (count < 0)
    return -1;
  ab_log("[apk] managed compatibility assembly installed");
  return 0;
}

int ab_apk_extract_assets(const char *root) {
  char marker[2048];
  struct stat st;
  int marker_fd;
  if (!root || snprintf(marker, sizeof(marker), "%s/assets/.zombievilleusa-assets",
                        root) >= (int)sizeof(marker))
    return -1;
  if (stat(marker, &st) == 0) {
    for (size_t index = 0; index < g_entry_count; index++) {
      ZEntry *entry = &g_entries[index];
      if (strncmp(entry->name, "assets/", 7) != 0)
        continue;
      if (write_split_asset(root, entry->name) != 0) {
        ab_log("[apk] split asset repair failed: %s", entry->name);
        return -1;
      }
    }
    return copy_managed_override(root);
  }
  ab_log("[apk] extracting assets beside the port");
  for (size_t index = 0; index < g_entry_count; index++) {
    ZEntry *entry = &g_entries[index];
    if (strncmp(entry->name, "assets/", 7) != 0)
      continue;
    if (write_asset(root, entry->name) != 0) {
      ab_log("[apk] asset extraction failed: %s", entry->name);
      return -1;
    }
    if (write_split_asset(root, entry->name) != 0) {
      ab_log("[apk] split asset join failed: %s", entry->name);
      return -1;
    }
  }
  if (copy_managed_override(root) != 0)
    return -1;
  marker_fd = open(marker, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (marker_fd < 0 || write(marker_fd, "1\n", 2) != 2) {
    if (marker_fd >= 0)
      close(marker_fd);
    return -1;
  }
  close(marker_fd);
  ab_log("[apk] asset extraction complete");
  return 0;
}

/* Entrada CRUA do zip (caminho completo, ex. "lib/armeabi-v7a/libX.so").
 * Usado para carregar a .so do convidado direto do APK do dono, sem nunca
 * gravar dado de jogo em disco. */
void *ab_apk_entry(const char *zip_path, size_t *out_size) {
  ZEntry *e = zip_path ? hash_find(zip_path, strlen(zip_path)) : NULL;
  const unsigned char *data;
  if (out_size)
    *out_size = 0;
  if (!e)
    return NULL;
  data = entry_data(e);
  if (!data)
    return NULL;
  {
    unsigned char *out = malloc(e->uncomp_size ? e->uncomp_size : 1);
    if (!out)
      return NULL;
    if (e->method == 0) {
      memcpy(out, data, e->uncomp_size);
    } else if (e->method == 8) {
      z_stream zs;
      int rc;
      memset(&zs, 0, sizeof(zs));
      zs.next_in = (Bytef *)data;
      zs.avail_in = e->comp_size;
      zs.next_out = out;
      zs.avail_out = e->uncomp_size;
      if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        free(out);
        return NULL;
      }
      rc = inflate(&zs, Z_FINISH);
      inflateEnd(&zs);
      if (rc != Z_STREAM_END && rc != Z_OK) {
        free(out);
        return NULL;
      }
    } else {
      free(out);
      return NULL;
    }
    if (out_size)
      *out_size = e->uncomp_size;
    return out;
  }
}

const void *ab_apk_asset(const char *name, size_t *out_size, int *out_owned) {
  ZEntry *e = lookup_asset(name);
  const unsigned char *data;
  if (out_size)
    *out_size = 0;
  if (out_owned)
    *out_owned = 0;
  if (!e)
    return NULL;
  data = entry_data(e);
  if (!data)
    return NULL;
  if (e->method == 0) {
    if (out_size)
      *out_size = e->uncomp_size;
    return data;
  }
  if (e->method != 8)
    return NULL;
  {
    unsigned char *out = malloc(e->uncomp_size ? e->uncomp_size : 1);
    z_stream zs;
    int rc;
    if (!out)
      return NULL;
    memset(&zs, 0, sizeof(zs));
    zs.next_in = (Bytef *)data;
    zs.avail_in = e->comp_size;
    zs.next_out = out;
    zs.avail_out = e->uncomp_size;
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
      free(out);
      return NULL;
    }
    rc = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    if (rc != Z_STREAM_END && rc != Z_OK) {
      free(out);
      return NULL;
    }
    if (out_size)
      *out_size = e->uncomp_size;
    if (out_owned)
      *out_owned = 1;
    return out;
  }
}
