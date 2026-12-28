// SPDX-License-Identifier: MIT
#include "../app/discovery.h"
#include "../app/mesh/packet.h"
#include "mesh_vectors.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Additional independent vectors generated as in mesh_vectors.h. Even the
// structurally malformed payloads here have correct signatures or MACs.
static const uint8_t test_tx[] = {
    0x16, 0x00, 0xd9, 0x2e, 0x49, 0x34, 0x74, 0x86, 0x53, 0x3d, 0xe3,
    0xc0, 0x68, 0x30, 0xf3, 0x70, 0x59, 0x23, 0x5d, 0x90, 0xda,
};

static const uint8_t block_aligned[] = {
    0x16, 0x00, 0xd9, 0xcc, 0x42, 0x58, 0xd2, 0x99, 0x23, 0x05, 0x03,
    0xb3, 0x2c, 0x58, 0x35, 0x40, 0xac, 0x26, 0x66, 0xa9, 0x95,
};

static const uint8_t controls[] = {
    0x16, 0x00, 0xd9, 0x35, 0xb1, 0x8b, 0xa7, 0x7a, 0x2b, 0x85,
    0x0d, 0x87, 0x40, 0x14, 0x94, 0xe7, 0x83, 0x2d, 0xed, 0xc7,
    0x62, 0xfd, 0xe1, 0x36, 0xd0, 0x2c, 0xd6, 0x8b, 0xd2, 0xfd,
    0x02, 0xd0, 0xe8, 0xbd, 0x50, 0x2c, 0x41,
};

static const uint8_t wrong_type[] = {
    0x16, 0x00, 0xd9, 0x04, 0x86, 0xc7, 0xb2, 0xf6, 0x50, 0x2b, 0x03,
    0x99, 0x44, 0xdc, 0x37, 0xb5, 0x12, 0x96, 0x29, 0x48, 0x8a,
};

static const uint8_t empty[] = {
    0x16, 0x00, 0xd9, 0x9e, 0xc9, 0x49, 0x9d, 0x1c, 0xfa, 0x94, 0x3c,
    0xc6, 0x23, 0xda, 0xb3, 0xeb, 0x41, 0xcc, 0x07, 0x11, 0xb4,
};

static const uint8_t embedded_nul[] = {
    0x16, 0x00, 0xd9, 0xde, 0x52, 0xdc, 0x92, 0x71, 0x86, 0x49, 0xc4,
    0x35, 0xfd, 0x9e, 0xb2, 0x53, 0xe5, 0xe7, 0x9d, 0x91, 0xbd,
};

static const uint8_t invalid_utf8[] = {
    0x16, 0x00, 0xd9, 0xb0, 0xc3, 0x5f, 0xdb, 0x7a, 0xd9, 0xac, 0xba,
    0x53, 0x7c, 0xbf, 0x7a, 0xc9, 0xc9, 0x55, 0xec, 0xa1, 0x6e,
};

static const uint8_t nameless[] = {
    0x11, 0x00, 0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b,
    0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6,
    0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a, 0x00, 0xf1,
    0x53, 0x65, 0xff, 0x3c, 0x1f, 0x77, 0xa6, 0xfd, 0x44, 0x53, 0x72, 0x86,
    0x2c, 0xcb, 0x28, 0x6d, 0xda, 0x13, 0xb9, 0x19, 0x06, 0x42, 0xc0, 0x6e,
    0xdb, 0x88, 0x55, 0xd5, 0xba, 0xbd, 0x68, 0x0e, 0x15, 0x9c, 0x62, 0xa3,
    0xf4, 0xe5, 0xa6, 0xb1, 0x74, 0x0c, 0x99, 0x4f, 0x9c, 0x41, 0x0f, 0x96,
    0xae, 0xab, 0x7e, 0xa7, 0x26, 0x9f, 0x47, 0xc2, 0x64, 0xbd, 0xb3, 0x01,
    0xf9, 0x81, 0x04, 0xa0, 0x6f, 0x00, 0x01,
};

static const uint8_t truncated_features[] = {
    0x11, 0x00, 0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b,
    0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6,
    0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a, 0x00, 0xf1,
    0x53, 0x65, 0x91, 0x98, 0x88, 0xa6, 0x9c, 0x5e, 0x4b, 0x8a, 0x7e, 0x30,
    0x99, 0xd2, 0x14, 0x24, 0x58, 0x63, 0x61, 0x96, 0x7e, 0x9a, 0xfe, 0x6b,
    0x21, 0xc3, 0x22, 0xf4, 0xd8, 0xd6, 0xed, 0xfa, 0x4e, 0x6c, 0x19, 0xe9,
    0xa7, 0x23, 0xdf, 0x7e, 0xf3, 0x94, 0x7c, 0xea, 0x24, 0xc8, 0xa0, 0x86,
    0x06, 0x5a, 0x75, 0xdf, 0x03, 0x50, 0xed, 0x45, 0x5f, 0xbd, 0x6c, 0xe6,
    0x66, 0x24, 0xba, 0x49, 0xf7, 0x0e, 0x62, 0x01, 0x02, 0x03,
};

static const uint8_t truncated_gps[] = {
    0x11, 0x00, 0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5,
    0x4b, 0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3,
    0xda, 0xa6, 0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51,
    0x1a, 0x00, 0xf1, 0x53, 0x65, 0x58, 0x3f, 0xf6, 0xdd, 0x3e, 0xd4,
    0x17, 0x19, 0x47, 0x5c, 0xaf, 0xa1, 0xf7, 0xfb, 0x3a, 0x1e, 0xe9,
    0x9c, 0x79, 0x5f, 0xf2, 0xd5, 0x34, 0xe6, 0xbb, 0xf2, 0x2d, 0x1f,
    0x57, 0x18, 0x5c, 0xe5, 0xe2, 0x22, 0x5c, 0x06, 0x3d, 0xe5, 0xf0,
    0xa8, 0xc1, 0xb2, 0x56, 0x7a, 0x20, 0x7c, 0xb5, 0xe5, 0x2c, 0xeb,
    0xab, 0x05, 0xb8, 0x9b, 0x0f, 0xb4, 0xe0, 0x8d, 0xc3, 0x75, 0x1d,
    0x3a, 0xbe, 0x0f, 0x11, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
};

static void reject(const uint8_t *data, size_t len) {
  MeshPacket p = {.text = "previous",
                  .timestamp = 1,
                  .verified = true,
                  .channel_mac = true};
  mesh_parse(&p, data, len);
  assert(p.label && p.label[0] && !p.verified && !p.channel_mac);
  assert(!p.text[0] && !p.timestamp);
}

static void check_adverts(void) {
  MeshPacket p;
  mesh_parse(&p, test_advert, sizeof(test_advert));
  assert(p.verified && !p.channel_mac && !strcmp(p.label, "Advert OK"));
  assert(p.hops == 2 && p.type == 4 && p.timestamp == 1700000000);
  assert(!strcmp(p.text, "Hilltop"));
  assert(p.advert_type == 2 && p.path == 0x82 && p.latitude == 51507400);
  assert((int32_t)p.longitude == -127800 &&
         !memcmp(p.key, test_advert + 12, 32));
  mesh_parse(&p, nameless, sizeof(nameless));
  assert(p.verified && !p.channel_mac && !p.text[0] &&
         p.timestamp == 1700000000);
  reject(truncated_features, sizeof(truncated_features));
  reject(truncated_gps, sizeof(truncated_gps));

  uint8_t frame[sizeof(test_advert)];
  memcpy(frame, test_advert, sizeof(frame));
  // Repeater path changes do not affect the signed body.
  frame[6] ^= 1;
  mesh_parse(&p, frame, sizeof(frame));
  assert(p.verified && !strcmp(p.text, "Hilltop"));
  // Public key, timestamp, R, S, flags, GPS, feature bits and final name.
  static const size_t offsets[] = {12,  44,  48,  80,
                                   112, 113, 121, sizeof(frame) - 1};
  for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
    frame[offsets[i]] ^= 1;
    reject(frame, sizeof(frame));
    frame[offsets[i]] ^= 1;
  }
  frame[48] ^= 1;
  mesh_parse(&p, frame, sizeof(frame));
  assert(!strcmp(p.label, "Bad signature"));

  // Degenerate key and signature encodings are not signed identities.
  memset(frame + 12, 0, 32);
  memset(frame + 48, 0, 64);
  reject(frame, sizeof(frame));
  frame[12] = frame[48] = 1;
  reject(frame, sizeof(frame));
  memcpy(frame, test_advert, sizeof(frame));
  memset(frame + 80, 0xff, 32);
  reject(frame, sizeof(frame));
}

static void check_channel(void) {
  MeshPacket p;
  mesh_parse(&p, test_channel, sizeof(test_channel));
  assert(p.channel_mac && !p.verified && !strcmp(p.label, "#test MAC"));
  assert(p.type == 5 && p.hops == 2 && p.timestamp == 1700000001);
  assert(!strcmp(p.text, "Ada: Hello from MeshCore"));
  reject(other_channel, sizeof(other_channel));
  mesh_parse(&p, block_aligned, sizeof(block_aligned));
  assert(p.channel_mac && p.timestamp == UINT32_MAX &&
         !strcmp(p.text, "Z: 01234567"));
  mesh_parse(&p, controls, sizeof(controls));
  assert(p.channel_mac && !strcmp(p.text, "Z: \xc3\xb6  Test  "));
  reject(wrong_type, sizeof(wrong_type));
  reject(empty, sizeof(empty));
  reject(embedded_nul, sizeof(embedded_nul));
  reject(invalid_utf8, sizeof(invalid_utf8));

  uint8_t frame[sizeof(test_channel)];
  memcpy(frame, test_channel, sizeof(frame));
  // Every channel, MAC and ciphertext byte matters.
  for (size_t i = 6; i < sizeof(frame); ++i) {
    frame[i] ^= 1;
    reject(frame, sizeof(frame));
    frame[i] ^= 1;
  }
  frame[6] ^= 1;
  mesh_parse(&p, frame, sizeof(frame));
  assert(!strcmp(p.label, "Group"));
  frame[6] ^= 1;
  frame[0] = 0x19; // Group data is not chat, even with a correct MAC.
  reject(frame, sizeof(frame));

  uint8_t built[255];
  size_t len = mesh_channel_packet(built, 1700000002, "FZ: Test");
  assert(sizeof(test_tx) == len && !memcmp(built, test_tx, len));
  mesh_parse(&p, built, len);
  assert(p.channel_mac && !p.verified && !p.hops && p.type == 5);
  assert(p.timestamp == 1700000002 && !strcmp(p.text, "FZ: Test"));
  assert(p.path == 0xff);
  char text[237];
  memset(text, 'a', sizeof(text));
  text[236] = 0;
  assert(!mesh_channel_packet(built, 100, text));
  for (size_t n = 235; n; n--) {
    text[n] = 0;
    len = mesh_channel_packet(built, 101, text);
    mesh_parse(&p, built, len);
    assert(p.channel_mac && p.timestamp == 101 && !strcmp(p.text, text));
  }
  assert(!mesh_channel_packet(built, 100, ""));
}

static void check_configured_channels(void) {
  static const uint8_t public_key[16] = {0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd,
                                         0xea, 0x6a, 0xc9, 0xe5, 0xed, 0xba,
                                         0xa1, 0x15, 0xcd, 0x72};
  // The wire hash collides with #test, but the PSKs are different.
  static const uint8_t private_key[16] = {0xa1, 0x02, 0xb3, 0x04, 0xc5, 0x06,
                                          0xd7, 0x08, 0xe9, 0x0a, 0xfb, 0x0c,
                                          0x1d, 0x2e, 0x3f, 0x0b};
  static const uint8_t private_frame[] = {
      0x16, 0x00, 0xd9, 0xc4, 0x2a, 0x17, 0x3f, 0xad, 0xdb, 0xb9,
      0x46, 0xfb, 0x26, 0xa8, 0x43, 0xfa, 0x24, 0x94, 0x0c, 0xd2,
      0xa4, 0xc4, 0x78, 0xb0, 0x24, 0x50, 0x04, 0xbe, 0x9c, 0xc0,
      0x9c, 0x71, 0x01, 0x5a, 0x84, 0xe1, 0x2d,
  };
  // A valid frame under an all-zero PSK must not open through a disabled slot.
  static const uint8_t zero_key[16] = {0};
  static const uint8_t zero_frame[] = {
      0x16, 0x00, 0x37, 0x62, 0x19, 0x82, 0x84, 0xa1, 0x0d, 0x30, 0x80,
      0x0b, 0x51, 0xf9, 0x1b, 0xba, 0xdb, 0x93, 0x37, 0xf9, 0xdf,
  };
  MeshChannel slots[4];
  mesh_channel_init(&slots[0], mesh_test_channel.key);
  mesh_channel_init(&slots[1], zero_key);
  mesh_channel_init(&slots[2], public_key);
  mesh_channel_init(&slots[3], private_key);
  assert(slots[0].hash == 0xd9 && slots[1].hash == 0x37 &&
         slots[2].hash == 0x11 && slots[3].hash == 0xd9);

  MeshPacket p;
  mesh_parse_channels(&p, test_channel, sizeof(test_channel), slots, 4);
  assert(p.channel_mac && !p.verified && p.channel == 0 &&
         p.timestamp == 1700000001 &&
         !strcmp(p.text, "Ada: Hello from MeshCore"));
  mesh_parse_channels(&p, other_channel, sizeof(other_channel), slots, 4);
  assert(p.channel_mac && !p.verified && p.channel == 2 &&
         p.timestamp == 1700000001 &&
         !strcmp(p.text, "Ada: Hello from MeshCore"));
  mesh_parse_channels(&p, private_frame, sizeof(private_frame), slots, 4);
  assert(p.channel_mac && !p.verified && p.channel == 3 &&
         p.timestamp == 0x12345678 && !strcmp(p.text, "N: Private channel"));
  assert(!strcmp(p.label, "Group MAC"));

  uint8_t built[255];
  size_t len = mesh_channel_packet_for(built, 0x12345678, "N: Private channel",
                                       &slots[3]);
  assert(len == sizeof(private_frame) && !memcmp(built, private_frame, len));
  built[3] ^= 1;
  mesh_parse_channels(&p, built, len, slots, 4);
  assert(!p.channel_mac && !p.text[0] && !p.timestamp &&
         !strcmp(p.label, "Group"));
  mesh_parse_channels(&p, zero_frame, sizeof(zero_frame), slots, 4);
  assert(!p.channel_mac && !p.text[0] && !strcmp(p.label, "Group"));
  assert(!mesh_channel_packet_for(built, 42, "Disabled", &slots[1]));

  mesh_parse_channels(&p, test_channel, sizeof(test_channel), NULL, 0);
  assert(!p.channel_mac && !p.text[0] && !strcmp(p.label, "Group"));
  mesh_channel_init(&slots[2], zero_key);
  mesh_channel_init(&slots[3], public_key);
  mesh_parse_channels(&p, other_channel, sizeof(other_channel), slots, 4);
  assert(p.channel_mac && p.channel == 3 && p.timestamp == 1700000001);
  mesh_parse_channels(&p, private_frame, sizeof(private_frame), slots, 4);
  assert(!p.channel_mac && !p.text[0] && !strcmp(p.label, "Group"));
}

static void check_envelopes(void) {
  MeshPacket p;
  reject(NULL, 0);
  for (size_t i = 0; i < sizeof(test_advert); ++i)
    reject(test_advert, i);
  for (size_t i = 0; i < sizeof(test_channel); ++i)
    reject(test_channel, i);
  uint8_t frame[256] = {0};
  memcpy(frame, test_tx, sizeof(test_tx));
  reject(frame, sizeof(frame));
  frame[0] |= 0x40; // unsupported payload version
  reject(frame, sizeof(test_tx));
  frame[0] = 0x16;
  frame[1] = 0xc0; // reserved width, even for zero hops
  reject(frame, sizeof(test_tx));
  frame[1] = 0x41; // declared hops extend into the ciphertext
  reject(frame, sizeof(test_tx));
  frame[1] = 0x61; // 33 x 2 exceeds MeshCore's 64-byte path limit
  memcpy(frame + 68, test_tx + 2, sizeof(test_tx) - 2);
  reject(frame, 68 + sizeof(test_tx) - 2);
  frame[1] = 0x60;
  memcpy(frame + 66, test_tx + 2, sizeof(test_tx) - 2);
  mesh_parse(&p, frame, 66 + sizeof(test_tx) - 2);
  assert(p.channel_mac && p.hops == 32 && !strcmp(p.text, "FZ: Test"));

  // Transport direct, one-byte hashes, three hops, 4- and 6-byte ACK.
  static const uint8_t ack[] = {0x0f, 1, 2, 3, 4, 3, 5, 6, 7, 8, 9, 10, 11};
  mesh_parse(&p, ack, sizeof(ack));
  assert(p.type == 3 && p.hops == 3 && !strcmp(p.label, "ACK"));
  assert(!p.channel_mac && !p.verified && !p.text[0]);
  static const uint8_t ack_extra[] = {0x0f, 1, 2, 3,  4,  3,  5, 6,
                                      7,    8, 9, 10, 11, 12, 13};
  mesh_parse(&p, ack_extra, sizeof(ack_extra));
  assert(p.type == 3 && !strcmp(p.label, "ACK"));
  mesh_parse(&p, ack, sizeof(ack) - 1);
  assert(!strcmp(p.label, "Invalid"));
}

int main(void) {
  DiscoveryLimit limit = {0};
  for (unsigned i = 0; i < DiscoveryBurst; ++i)
    assert(discovery_allow(&limit, UINT32_MAX - 100, 60000));
  assert(!discovery_allow(&limit, 59898, 60000));
  assert(discovery_allow(&limit, 59899, 60000));
  check_adverts();
  check_channel();
  check_configured_channels();
  check_envelopes();
  puts("MeshCore packet checks passed");
  return 0;
}
