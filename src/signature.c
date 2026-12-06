/* Notary signature tags (COMMITS.md, "Signing Convention v1"): checking one a notary returned, and storing it. */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#define TIG_SIGNATURE_BEGIN_LINE "-----BEGIN SSH SIGNATURE-----"
/* YYYYMMDDTHHMMSSZ */
#define TIG_SIGNATURE_TIME_LENGTH 16

typedef struct tig_tag_fields {
  const char *object;
  size_t object_length;
  const char *type;
  size_t type_length;
  const char *name;
  size_t name_length;
  const char *tagger;
  size_t tagger_length;
  /* the message, up to the signature */
  const char *message;
  size_t message_length;
  /* the signature, to the end */
  const char *signature;
  size_t signature_length;
} tig_tag_fields;

/* the line at *at, without its line break, moving *at past it; 0 at the end */
static int tig_next_line(const char **at, const char *end, const char **line, size_t *length) {
  const char *start = *at;
  const char *stop = start;

  if (start >= end) {
    return 0;
  }
  while (stop < end && *stop != '\n') {
    ++stop;
  }
  *line = start;
  *length = (size_t)(stop - start);
  *at = stop < end ? stop + 1 : stop;
  return 1;
}

/* the value of a "name value" header line, or NULL if the line isn't that header */
static const char *tig_header_value(const char *line, size_t length, const char *name, size_t *value_length) {
  size_t name_length = strlen(name);

  if (length <= name_length || memcmp(line, name, name_length) != 0 || line[name_length] != ' ') {
    return 0;
  }
  *value_length = length - name_length - 1;
  return line + name_length + 1;
}

/* splits a tag object into its headers, message and signature */
static tig_status tig_read_tag(const char *tag, size_t length, tig_tag_fields *fields, const char *context) {
  static const char *const headers[] = {"object", "type", "tag", "tagger"};
  const char *at = tag;
  const char *end = tag + length;
  const char *line;
  size_t line_length;
  size_t i;

  memset(fields, 0, sizeof(*fields));
  if (memchr(tag, '\0', length) != 0) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag contains a NUL byte");
  }
  for (i = 0; i < sizeof(headers) / sizeof(headers[0]); ++i) {
    const char *value = 0;
    size_t value_length = 0;

    if (tig_next_line(&at, end, &line, &line_length)) {
      value = tig_header_value(line, line_length, headers[i], &value_length);
    }
    if (value == 0) {
      return tig__fail(TIG_ERROR_REJECTED, context, "not a tag object: its headers are missing or out of order");
    }
    switch (i) {
      case 0: fields->object = value; fields->object_length = value_length; break;
      case 1: fields->type = value; fields->type_length = value_length; break;
      case 2: fields->name = value; fields->name_length = value_length; break;
      default: fields->tagger = value; fields->tagger_length = value_length; break;
    }
  }
  if (!tig_next_line(&at, end, &line, &line_length) || line_length != 0) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag has extra headers");
  }

  fields->message = at;
  while (tig_next_line(&at, end, &line, &line_length)) {
    if (line_length >= strlen(TIG_SIGNATURE_BEGIN_LINE) &&
        memcmp(line, TIG_SIGNATURE_BEGIN_LINE, strlen(TIG_SIGNATURE_BEGIN_LINE)) == 0) {
      fields->message_length = (size_t)(line - fields->message);
      fields->signature = line;
      fields->signature_length = (size_t)(end - line);
      return TIG_OK;
    }
  }
  return tig__fail(TIG_ERROR_REJECTED, context, "the tag isn't signed");
}

static int tig_equals(const char *value, size_t length, const char *expected) {
  return expected != 0 && length == strlen(expected) && memcmp(value, expected, length) == 0;
}

/* the digits at text as a number; -1 if any isn't a digit */
static int64_t tig_digits(const char *text, size_t count) {
  int64_t value = 0;
  size_t i;

  for (i = 0; i < count; ++i) {
    if (text[i] < '0' || text[i] > '9') {
      return -1;
    }
    value = value * 10 + (text[i] - '0');
  }
  return value;
}

/* tig/sig/YYYYMMDDTHHMMSSZ as seconds since the epoch; -1 if it isn't one */
static int64_t tig_signature_name_time(const char *name, size_t length) {
  const char *time = name + strlen(TIG_SIGNATURE_TAG_PREFIX);
  int64_t year, month, day, hour, minute, second;

  if (length != strlen(TIG_SIGNATURE_TAG_PREFIX) + TIG_SIGNATURE_TIME_LENGTH ||
      memcmp(name, TIG_SIGNATURE_TAG_PREFIX, strlen(TIG_SIGNATURE_TAG_PREFIX)) != 0 || time[8] != 'T' ||
      time[15] != 'Z') {
    return -1;
  }
  year = tig_digits(time, 4);
  month = tig_digits(time + 4, 2);
  day = tig_digits(time + 6, 2);
  hour = tig_digits(time + 9, 2);
  minute = tig_digits(time + 11, 2);
  second = tig_digits(time + 13, 2);
  if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 ||
      minute > 59 || second < 0 || second > 59) {
    return -1;
  }
  return tig__days_from_civil(year, (int)month, (int)day) * 86400 + hour * 3600 + minute * 60 + second;
}

/* "Name <email> 1792504800 +0000" -> 1792504800; -1 if it isn't in UTC or doesn't parse */
static int64_t tig_tagger_time(const char *tagger, size_t length) {
  const char *close = 0;
  const char *at;
  size_t i;

  for (i = 0; i < length; ++i) {
    if (tagger[i] == '>') {
      close = tagger + i;
    }
  }
  if (close == 0 || length - (size_t)(close - tagger) < 8 || close[1] != ' ') {
    return -1;
  }
  at = close + 2;
  length -= (size_t)(at - tagger);
  if (length < 7 || memcmp(at + length - 6, " +0000", 6) != 0 || length - 6 > 12) {
    return -1;
  }
  return tig_digits(at, length - 6);
}

/* the value of "Name: value" lines in the message; NULL if there isn't exactly one */
static const char *tig_message_field(const tig_tag_fields *fields, const char *name, size_t *value_length) {
  const char *at = fields->message;
  const char *end = fields->message + fields->message_length;
  const char *found = 0;
  const char *line;
  size_t line_length;
  size_t name_length = strlen(name);

  while (tig_next_line(&at, end, &line, &line_length)) {
    if (line_length >= name_length + 2 && memcmp(line, name, name_length) == 0 && line[name_length] == ':' &&
        line[name_length + 1] == ' ') {
      if (found != 0) {
        return 0;
      }
      found = line + name_length + 2;
      *value_length = line_length - name_length - 2;
    }
  }
  return found;
}

tig_status tig_signature_tag_check(const char *tag, size_t tag_length, const char *object, const char *issuer,
                                   const char *device, const char *issuer_keys, size_t issuer_keys_length,
                                   int64_t *unix_seconds) {
  static const char context[] = "tig_signature_tag_check";
  tig_tag_fields fields;
  const char *value;
  size_t value_length = 0;
  int64_t name_time;
  int64_t tagger_time;
  tig_status result;

  if (unix_seconds != 0) {
    *unix_seconds = 0;
  }
  if (tag == 0 || object == 0 || issuer == 0 || issuer[0] == '\0' || device == 0 || device[0] == '\0' ||
      issuer_keys == 0) {
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, context, "tag, object, issuer, device and issuer_keys are required");
  }
  if (strlen(object) != 40 && strlen(object) != 64) {
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, context, "object must be a full hexadecimal commit hash");
  }

  result = tig_read_tag(tag, tag_length, &fields, context);
  if (result != TIG_OK) {
    return result;
  }
  if (!tig_equals(fields.object, fields.object_length, object)) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag is for another object");
  }
  if (!tig_equals(fields.type, fields.type_length, "commit")) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag isn't of a commit");
  }
  name_time = tig_signature_name_time(fields.name, fields.name_length);
  tagger_time = tig_tagger_time(fields.tagger, fields.tagger_length);
  if (name_time < 0) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag's name isn't tig/sig/ and a time");
  }
  if (tagger_time < 0) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tagger time isn't in UTC");
  }
  if (name_time != tagger_time) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag's name doesn't match its tagger time");
  }

  value = tig_message_field(&fields, "TiG-Signature", &value_length);
  if (value == 0 || !tig_equals(value, value_length, "1")) {
    return tig__fail(TIG_ERROR_REJECTED, context, "not a TiG-Signature 1 tag");
  }
  value = tig_message_field(&fields, "Issuer", &value_length);
  if (value == 0 || !tig_equals(value, value_length, issuer)) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag is from another issuer");
  }
  value = tig_message_field(&fields, "Device", &value_length);
  if (value == 0 || !tig_equals(value, value_length, device)) {
    return tig__fail(TIG_ERROR_REJECTED, context, "the tag names another device");
  }

  /* the signature covers every line above it */
  result = tig_key_verify(issuer_keys, issuer_keys_length, issuer, "git", tagger_time, tag,
                          (size_t)(fields.signature - tag), fields.signature, fields.signature_length);
  if (result != TIG_OK) {
    return result;
  }
  if (unix_seconds != 0) {
    *unix_seconds = tagger_time;
  }
  return TIG_OK;
}

tig_status tig_signature_tag_store(tig_repository *repository, const char *tag, size_t tag_length, char *name,
                                   size_t name_size) {
  static const char context[] = "tig_signature_tag_store";
  tig_tag_fields fields;
  git_oid id;
  char *buffer;
  tig_status result;
  int error;

  if (name != 0 && name_size > 0) {
    name[0] = '\0';
  }
  if (repository == 0 || tag == 0) {
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, context, "repository and tag are required");
  }
  if (name != 0 && name_size < TIG_SIGNATURE_TAG_NAME_MAX) {
    return tig__fail(TIG_ERROR_BUFFER_TOO_SMALL, context, "name needs TIG_SIGNATURE_TAG_NAME_MAX bytes");
  }
  result = tig_read_tag(tag, tag_length, &fields, context);
  if (result != TIG_OK) {
    return result;
  }
  if (!tig_equals(fields.type, fields.type_length, "commit") ||
      tig_signature_name_time(fields.name, fields.name_length) < 0) {
    return tig__fail(TIG_ERROR_REJECTED, context, "not a signature tag: a tag of a commit, named tig/sig/ and a time");
  }

  /* libgit2 wants it NUL-terminated, and writes it as it is */
  buffer = (char *)malloc(tag_length + 1);
  if (buffer == 0) {
    return tig__fail(TIG_ERROR_GIT, context, "out of memory");
  }
  memcpy(buffer, tag, tag_length);
  buffer[tag_length] = '\0';
  error = git_tag_create_from_buffer(&id, repository->git, buffer, 0);
  free(buffer);
  if (error == GIT_EEXISTS) {
    return tig__fail(TIG_ERROR_EXISTS, context, "a signature tag of that name is already there");
  }
  if (error != 0) {
    return tig__fail_git(context);
  }
  if (name != 0) {
    memcpy(name, fields.name, fields.name_length);
    name[fields.name_length] = '\0';
  }
  return TIG_OK;
}
