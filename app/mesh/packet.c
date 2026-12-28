// SPDX-License-Identifier: MIT
// MeshCore v1: meshcore-dev/MeshCore src/Packet.{h,cpp}, AdvertDataHelpers
// and BaseChatMesh. See also Paul Timmins' Flipper-LoRa-Detect (MIT, 2026),
// tools/meshcore_advert.py, rx/app/payload.c and app/mc_public.c.
#include "packet.h"
#include "ed25519.h"
#include <string.h>

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

// Preserve UTF-8, replacing C0, DEL and C1 controls with spaces. Reject
// embedded NULs and invalid encodings rather than displaying a prefix.
static bool display_text(char *dst, const uint8_t *src, size_t len) {
  size_t used = 0;
  for (size_t i = 0; i < len;) {
    uint8_t c = src[i];
    if (!c)
      return false;
    if (c < 0x80) {
      dst[used++] = c < 32 || c == 127 ? ' ' : (char)c;
      ++i;
      continue;
    }
    if (c < 0xc2 || c > 0xf4)
      return false;
    unsigned width = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    if (len - i < width)
      return false;
    uint8_t next = src[i + 1];
    if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
        (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90))
      return false;
    for (unsigned j = 1; j < width; ++j)
      if ((src[i + j] & 0xc0) != 0x80)
        return false;
    if (c == 0xc2 && next < 0xa0) {
      dst[used++] = ' ';
    } else {
      memcpy(dst + used, src + i, width);
      used += width;
    }
    i += width;
  }
  dst[used] = '\0';
  return true;
}

bool mesh_text_valid(const uint8_t *text, size_t len) {
  char clean[177];
  return len && len < sizeof(clean) && display_text(clean, text, len) &&
         !memcmp(clean, text, len);
}

static bool coordinate_valid(const uint8_t *p, uint32_t limit) {
  // Signed little-endian microdegrees; compare the two valid unsigned ranges.
  uint32_t v = le32(p);
  return v <= limit || v >= 0u - limit;
}

static void advert(MeshPacket *out, const uint8_t *body, size_t len) {
  // Public key || timestamp || signature || flags and optional app fields.
  enum { Prefix = 36, AppOffset = Prefix + 64, MaxApp = 32 };
  if (len <= AppOffset || len > AppOffset + MaxApp)
    return;
  const uint8_t *app = body + AppOffset;
  size_t app_len = len - AppOffset;
  uint8_t flags = app[0];
  size_t pos = 1;
  if (flags & 0x10) {
    if (app_len < 9 || !coordinate_valid(app + 1, 90000000) ||
        !coordinate_valid(app + 5, 180000000))
      return;
    pos += 8;
  }
  if (flags & 0x20)
    pos += 2; // Feature word 1
  if (flags & 0x40)
    pos += 2; // Feature word 2
  if (pos > app_len || ((flags & 0x80) != 0) != (pos < app_len))
    return;

  uint8_t message[Prefix + MaxApp];
  memcpy(message, body, Prefix);
  memcpy(message + Prefix, app, app_len);
  if (mesh_ed25519_check(body + Prefix, body, message, Prefix + app_len) != 0) {
    out->label = "Bad signature";
    return;
  }
  if (!display_text(out->text, app + pos, app_len - pos)) {
    out->text[0] = '\0';
    return;
  }
  out->timestamp = le32(body + 32);
  memcpy(out->key, body, sizeof(out->key));
  out->advert_type = flags & 15;
  out->advert = body;
  out->advert_size = len;
  if (flags & 0x10) {
    out->latitude = le32(app + 1);
    out->longitude = le32(app + 5);
  }
  out->verified = true;
  out->label = "Advert OK";
}

static void group_text(MeshPacket *out, const uint8_t *body, size_t len,
                       const MeshChannel *channels, size_t count) {
  uint8_t plain[MeshMaxCiphertext];
  out->label = "Group";
  for (size_t i = 0; i < count && i <= UINT8_MAX; ++i) {
    if (!mesh_channel_open(plain, body, len, &channels[i]) ||
        (plain[4] >> 2) != 0)
      continue;
    // The two low flag bits are the attempt number. The remaining bytes
    // after timestamp and flags are the complete, zero-padded chat line.
    size_t end = len - 3;
    while (end > 5 && !plain[end - 1])
      --end;
    if (end == 5 || !display_text(out->text, plain + 5, end - 5)) {
      out->text[0] = '\0';
      continue;
    }
    out->timestamp = le32(plain);
    out->channel = (uint8_t)i;
    out->channel_mac = true;
    out->label = "Group MAC";
    return;
  }
}

void mesh_parse_channels(MeshPacket *out, const uint8_t *data, size_t len,
                         const MeshChannel *channels, size_t count) {
  *out = (MeshPacket){.label = "Invalid"};
  if (!data || len < 2 || len > 255 || data[0] >> 6)
    return;
  unsigned route = data[0] & 3;
  // Both transport routes insert two 16-bit codes before path_len.
  size_t pos = route == 0 || route == 3 ? 5 : 1;
  if (pos >= len)
    return;
  uint8_t path = data[pos++];
  unsigned width = 1 + (path >> 6);
  size_t bytes = (path & 63) * width;
  if (width == 4 || bytes > 64 || bytes >= len - pos)
    return;
  pos += bytes;
  out->hops = path & 63;
  out->path = route == 0 || route == 1 ? path : 0xff;
  out->type = (data[0] >> 2) & 15;
  const uint8_t *body = data + pos;
  size_t n = len - pos;
  switch (out->type) {
  case 0:
  case 1:
  case 2:
  case 8:
    // Destination/source hashes, MAC and encrypted blocks.
    if (n >= 20 && (n - 4) % 16 == 0) {
      if (out->type == 0)
        out->label = "Request";
      if (out->type == 1)
        out->label = "Response";
      if (out->type == 2)
        out->label = "Direct";
      if (out->type == 8)
        out->label = "Path";
    }
    break;
  case 3:
    // MeshCore sends a 4-byte tag, optionally followed by extra hash bytes.
    if (n >= 4)
      out->label = "ACK";
    break;
  case 4:
    advert(out, body, n);
    break;
  case 5:
    if (n >= 19 && (n - 3) % 16 == 0)
      group_text(out, body, n, channels, count);
    break;
  case 6:
    if (n >= 19 && (n - 3) % 16 == 0)
      out->label = "Group data";
    break;
  case 7:
    if (n >= 51 && (n - 35) % 16 == 0)
      out->label = "Anon request";
    break;
  case 9:
    if (n >= 9)
      out->label = "Trace";
    break;
  case 10:
    out->label = "Multipart";
    break;
  case 11:
    if ((body[0] & 0xf0) == 0x80 && n >= 6)
      out->label = "Discovery";
    else if ((body[0] & 0xf0) == 0x90 && n >= 14)
      out->label = "Discover reply";
    else
      out->label = "Control";
    break;
  case 15:
    out->label = "Custom";
    break;
  default:
    out->label = "Unknown";
    break;
  }
}

void mesh_parse(MeshPacket *out, const uint8_t *data, size_t len) {
  mesh_parse_channels(out, data, len, &mesh_test_channel, 1);
  if (out->channel_mac)
    out->label = "#test MAC";
}
