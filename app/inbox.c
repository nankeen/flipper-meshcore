// SPDX-License-Identifier: MIT
#include "inbox.h"
#include <stddef.h>
#include <string.h>

#ifndef INBOX_DIR
#include "traffic.h"
#define INBOX_DIR TRAFFIC_DIR
#endif

#define INBOX INBOX_DIR "/inbox.bin"
#define STAGED INBOX_DIR "/inbox.tmp"
#define BACKUP INBOX_DIR "/inbox.bak"

typedef struct {
  uint8_t magic[4];
  uint8_t version, first, count, reserved;
} InboxHeader;

// Companion/Flipper MBX1 records use natural ARM layout, including tail padding.
enum { RecordSize = 176, PayloadSize = 174, ChannelLimit = 40 };
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "MBX1 byte order");
_Static_assert(sizeof(InboxHeader) == 8 && sizeof(InboxMessage) == RecordSize &&
                   offsetof(InboxMessage, direct) == 12 &&
                   offsetof(InboxMessage, text) == 13,
               "MBX1 layout");
static const InboxHeader empty = {{'M', 'B', 'X', '1'}, 1, 0, 0, 0};

typedef enum { Bad, Missing, Primary, Backup, Partial } Source;

static bool valid(const InboxMessage *message) {
  return message->direct <= 1 && message->channel < ChannelLimit &&
         memchr(message->text, 0, sizeof(message->text));
}

static bool read_message(File *file, InboxMessage *message) {
  return storage_file_read(file, message, RecordSize) == RecordSize &&
         valid(message);
}

static Source open_file(File *file, const char *path, InboxHeader *header) {
  if (!storage_file_open(file, path, FSAM_READ, FSOM_OPEN_EXISTING)) {
    FS_Error error = storage_file_get_error(file);
    storage_file_close(file);
    return error == FSE_NOT_EXIST ? Missing : Bad;
  }
  uint64_t size = storage_file_size(file);
  size_t bytes = size < sizeof(*header) ? (size_t)size : sizeof(*header);
  Source source = Bad;
  if (storage_file_get_error(file) == FSE_OK &&
      (!bytes || storage_file_read(file, header, bytes) == bytes)) {
    if (bytes == sizeof(*header) && !memcmp(header->magic, empty.magic, 4) &&
        header->version == 1 && header->first < InboxLimit &&
        header->count <= InboxLimit &&
        size == sizeof(*header) + header->count * RecordSize)
      return Primary;
    // The first byte of our provisional primary is zero until publication.
    // Recognize a short initial write too, but only use it with a backup.
    if (!memcmp(header, "\0BX1\1\0", bytes < 6 ? bytes : 6) &&
        (bytes < 7 || header->count <= InboxLimit) &&
        (bytes < 8 || (!header->reserved &&
                       size <= sizeof(*header) + header->count * RecordSize)))
      source = Partial;
  }
  storage_file_close(file);
  return source;
}

// The primary wins once published. A missing or provisional primary uses the
// previous committed snapshot; a staged file alone is never authoritative.
static Source open_current(File *file, InboxHeader *header) {
  Source primary = open_file(file, INBOX, header);
  if (primary == Primary || primary == Bad)
    return primary;
  // In particular, don't mistake an unrelated empty primary for an interrupted
  // publication merely because a stale backup exists.
  if (primary == Partial) {
    if (open_file(file, STAGED, header) != Primary)
      return Bad;
    if (!storage_file_close(file))
      return Bad;
  }
  Source backup = open_file(file, BACKUP, header);
  if (backup == Primary)
    return primary == Partial ? Partial : Backup;
  // Creating the initial empty backup can itself be interrupted; it has no
  // previously committed messages to recover.
  if (primary == Missing && (backup == Missing || backup == Partial)) {
    *header = empty;
    return Missing;
  }
  return Bad;
}

static bool scan(Storage *storage, unsigned *count, const InboxMessage *match) {
  if (!storage)
    return false;
  File *file = storage_file_alloc(storage);
  InboxHeader header;
  Source source = open_current(file, &header);
  bool ok = source != Bad, found = false;
  if (source != Bad && source != Missing) {
    InboxMessage record;
    for (unsigned i = 0; ok && i < header.count; ++i) {
      ok = read_message(file, &record);
      if (ok && match && !found && record.direct &&
          record.timestamp == match->timestamp &&
          !memcmp(record.peer, match->peer, sizeof(record.peer)) &&
          !strcmp(record.text, match->text))
        found = true;
    }
    ok = storage_file_close(file) && ok;
  }
  storage_file_free(file);
  if (ok && count)
    *count = header.count;
  return ok && (!match || found);
}

bool inbox_open(Storage *storage, unsigned *count) {
  return scan(storage, count, NULL);
}

bool inbox_contains(Storage *storage, const InboxMessage *message) {
  return message->direct == 1 && valid(message) && scan(storage, NULL, message);
}

bool inbox_peek(Storage *storage, InboxMessage *message) {
  if (!storage)
    return false;
  File *file = storage_file_alloc(storage);
  InboxHeader header;
  Source source = open_current(file, &header);
  bool ok = false;
  if (source != Bad && source != Missing) {
    ok = header.count && read_message(file, message);
    ok = storage_file_close(file) && ok;
  }
  storage_file_free(file);
  return ok;
}

static bool remove_sidecar(Storage *storage, const char *path) {
  FileInfo info;
  FS_Error error = storage_common_stat(storage, path, &info);
  return error == FSE_NOT_EXIST ||
         (error == FSE_OK && !(info.flags & FSF_DIRECTORY) &&
          storage_common_remove(storage, path) == FSE_OK);
}

static bool finish_write(File *file, bool ok) {
  ok = ok && storage_file_sync(file);
  return storage_file_close(file) && ok;
}

static bool write_bytes(File *file, const void *data, size_t size) {
  return storage_file_write(file, data, size) == size;
}

// The SDK implements rename as copy+remove. Keep our source until a synced
// destination exists, using the caller's single-record scratch instead of an
// SDK copy buffer. When publishing, sync the body before writing the magic.
static bool copy_snapshot(File *src, File *dst, const char *from, const char *to,
                          bool publish, InboxMessage *scratch) {
  InboxHeader header = empty;
  if (from &&
      !(storage_file_open(src, from, FSAM_READ, FSOM_OPEN_EXISTING) &&
        storage_file_read(src, &header, sizeof(header)) == sizeof(header))) {
    storage_file_close(src);
    return false;
  }
  if (publish)
    header.magic[0] = 0;
  bool ok = storage_file_open(dst, to, FSAM_WRITE, FSOM_CREATE_NEW) &&
            write_bytes(dst, &header, sizeof(header));
  for (unsigned i = 0; ok && i < header.count; ++i)
    ok = read_message(src, scratch) && write_bytes(dst, scratch, RecordSize);
  if (from)
    ok = storage_file_close(src) && ok;
  if (publish && ok)
    ok = storage_file_sync(dst) && storage_file_seek(dst, 0, true) &&
         write_bytes(dst, empty.magic, 1);
  return finish_write(dst, ok);
}

enum { Pop = -1 };

static bool update(Storage *storage, unsigned *count, const InboxMessage *push,
                   int drop) {
  if (!storage || (push && !valid(push)))
    return false;
  File *src = storage_file_alloc(storage);
  InboxHeader old;
  Source source = open_current(src, &old);
  if (source == Bad) {
    storage_file_free(src);
    return false;
  }

  InboxMessage record;
  bool ok = true, change = push || (drop == Pop && old.count);
  if (!push && drop != Pop && old.count) {
    for (unsigned i = 0; ok && !change && i < old.count; ++i) {
      ok = read_message(src, &record);
      change = ok && !record.direct && record.channel == drop;
    }
    if (change)
      ok = storage_file_seek(src, sizeof(old), true);
  }
  if (ok && change && source == Partial) {
    // Validate the old snapshot before retiring the provisional primary.
    // Keep its stage in place until then, so recovery remains recognizable.
    for (unsigned i = 0; ok && i < old.count; ++i)
      ok = read_message(src, &record);
    ok = ok && storage_file_seek(src, sizeof(old), true) &&
         storage_common_remove(storage, INBOX) == FSE_OK;
    if (ok)
      source = Backup;
  }
  if (!ok || !change || !remove_sidecar(storage, STAGED)) {
    if (source != Missing)
      ok = storage_file_close(src) && ok;
    storage_file_free(src);
    if (!ok || change || drop == Pop)
      return false;
    *count = old.count;
    return true;
  }

  File *dst = storage_file_alloc(storage);
  InboxHeader next = empty;
  ok = storage_file_open(dst, STAGED, FSAM_WRITE, FSOM_CREATE_NEW) &&
       write_bytes(dst, &next, sizeof(next));
  for (unsigned i = 0; ok && i < old.count; ++i) {
    ok = read_message(src, &record);
    if (!ok || (push ? (i == 0 && old.count == InboxLimit)
                     : drop == Pop ? i == 0
                                   : !record.direct && record.channel == drop))
      continue;
    ok = write_bytes(dst, &record, RecordSize);
    ++next.count;
  }
  if (ok && push) {
    memcpy(&record, push, PayloadSize);
    memset((uint8_t *)&record + PayloadSize, 0, RecordSize - PayloadSize);
    ok = write_bytes(dst, &record, RecordSize);
    ++next.count;
  }
  ok = finish_write(dst, ok && storage_file_seek(dst, 0, true) &&
                             write_bytes(dst, &next, sizeof(next)));
  if (source != Missing)
    ok = storage_file_close(src) && ok;

  if (ok && (source == Primary || source == Missing))
    ok = remove_sidecar(storage, BACKUP) &&
         copy_snapshot(src, dst, source == Primary ? INBOX : NULL, BACKUP,
                       source == Missing, &record);
  if (ok && source == Primary)
    ok = storage_common_remove(storage, INBOX) == FSE_OK;
  if (ok)
    ok = copy_snapshot(src, dst, STAGED, INBOX, true, &record);
  storage_file_free(dst);
  storage_file_free(src);
  if (!ok)
    return false;

  *count = next.count;
  // Cleanup isn't part of committing: the new primary has already synced.
  storage_common_remove(storage, STAGED);
  storage_common_remove(storage, BACKUP);
  return true;
}

bool inbox_push(Storage *storage, unsigned *count, const InboxMessage *message) {
  return update(storage, count, message, Pop);
}

bool inbox_pop(Storage *storage, unsigned *count) {
  return update(storage, count, NULL, Pop);
}

bool inbox_clear_channel(Storage *storage, unsigned *count, uint8_t channel) {
  return update(storage, count, NULL, channel);
}
