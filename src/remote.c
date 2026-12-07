/* Sync with a Git remote, fast-forward only. Nothing here merges, forces or rewrites history. */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* where tig_fetch keeps each remote's branch and signature tags: refs/tig/remote/<name>/heads/... and .../tags/... */
#define TIG_REMOTE_REFS "refs/tig/remote/"
#define TIG_REMOTE_NAME_MAX 64

/* 1 to TIG_REMOTE_NAME_MAX letters, digits and '-', so it is one safe ref component */
static int tig_is_remote_name(const char *name) {
  size_t length = name != 0 ? strlen(name) : 0;
  size_t i;

  if (length == 0 || length > TIG_REMOTE_NAME_MAX) {
    return 0;
  }
  for (i = 0; i < length; ++i) {
    char c = name[i];

    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) {
      return 0;
    }
  }
  return 1;
}

#define TIG_CREDENTIAL_MAX 1024

typedef struct tig_remote_call {
  const tig_remote_options *options;
  const char *context;
  int asked;
  int auth_failed;
  /* the first ref the remote refused in a push, and why */
  char refused[256];
} tig_remote_call;

static int tig_remote_credentials(git_credential **out, const char *url, const char *username_from_url,
                                  unsigned int allowed_types, void *payload) {
  tig_remote_call *call = (tig_remote_call *)payload;
  char *username;
  char *password;
  tig_status result;
  int error;

  (void)username_from_url;
  /* asked again means the remote refused what was given; asked for a kind we don't have means we have nothing */
  if (call->asked || call->options->credentials == 0 || (allowed_types & GIT_CREDENTIAL_USERPASS_PLAINTEXT) == 0) {
    call->auth_failed = 1;
    git_error_set_str(GIT_ERROR_NET, call->asked ? "the remote refused the credentials"
                                                 : "the remote asked for credentials, and there are none");
    return GIT_EAUTH;
  }
  call->asked = 1;

  username = (char *)calloc(2, TIG_CREDENTIAL_MAX);
  if (username == 0) {
    git_error_set_oom();
    return -1;
  }
  password = username + TIG_CREDENTIAL_MAX;
  result = call->options->credentials(call->options->credentials_context, url, username, TIG_CREDENTIAL_MAX,
                                      password, TIG_CREDENTIAL_MAX);
  username[TIG_CREDENTIAL_MAX - 1] = '\0';
  password[TIG_CREDENTIAL_MAX - 1] = '\0';
  if (result != TIG_OK) {
    call->auth_failed = 1;
    git_error_set_str(GIT_ERROR_NET, "the remote asked for credentials, and there are none");
    error = GIT_EAUTH;
  } else {
    error = git_credential_userpass_plaintext_new(out, username, password);
  }
  /* libgit2 has its own copy now */
  memset(username, 0, 2 * TIG_CREDENTIAL_MAX);
  free(username);
  return error;
}

static int tig_remote_push_update(const char *refname, const char *status, void *payload) {
  tig_remote_call *call = (tig_remote_call *)payload;

  if (status != 0 && call->refused[0] == '\0') {
    snprintf(call->refused, sizeof(call->refused), "%s: %s", refname, status);
  }
  return 0;
}

/* maps a failure from libgit2 during a remote operation to a status */
static tig_status tig_fail_remote(const tig_remote_call *call, int error) {
  const git_error *last = git_error_last();
  const char *detail = last != 0 ? last->message : 0;

  if (call->auth_failed || error == GIT_EAUTH) {
    return tig__fail(TIG_ERROR_AUTH, call->context, detail);
  }
  if (last != 0 && (last->klass == GIT_ERROR_NET || last->klass == GIT_ERROR_HTTP || last->klass == GIT_ERROR_SSL ||
                    last->klass == GIT_ERROR_OS || last->klass == GIT_ERROR_SSH)) {
    return tig__fail(TIG_ERROR_NETWORK, call->context, detail);
  }
  return tig__fail(TIG_ERROR_GIT, call->context, detail);
}

static tig_status tig_remote_begin(tig_repository *repository, const tig_remote_options *options, const char *context,
                                   tig_remote_call *call, git_remote_callbacks *callbacks, git_remote **remote) {
  memset(call, 0, sizeof(*call));
  call->options = options;
  call->context = context;
  if (repository == 0 || options == 0 || options->url == 0 || options->url[0] == '\0') {
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, call->context, "repository and a remote URL are required");
  }
  if (options->user_agent != 0 && options->user_agent[0] != '\0' &&
      git_libgit2_opts(GIT_OPT_SET_USER_AGENT, options->user_agent) != 0) {
    return tig__fail_git(call->context);
  }
  if (git_remote_init_callbacks(callbacks, GIT_REMOTE_CALLBACKS_VERSION) != 0) {
    return tig__fail_git(call->context);
  }
  callbacks->credentials = tig_remote_credentials;
  callbacks->push_update_reference = tig_remote_push_update;
  callbacks->payload = call;
  if (git_remote_create_anonymous(remote, repository->git, options->url) != 0) {
    return tig__fail_git(call->context);
  }
  return TIG_OK;
}

/* the current branch's full name, e.g. refs/heads/main; TIG_ERROR_NOT_FOUND if HEAD is unborn */
static tig_status tig_current_branch(tig_repository *repository, char *out, size_t out_size, git_oid *tip,
                                     const char *context) {
  git_reference *head = 0;
  int error = git_repository_head(&head, repository->git);

  if (error == GIT_EUNBORNBRANCH || error == GIT_ENOTFOUND) {
    return TIG_ERROR_NOT_FOUND;
  }
  if (error != 0) {
    return tig__fail_git(context);
  }
  if (!git_reference_is_branch(head) || git_reference_target(head) == 0) {
    git_reference_free(head);
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, context, "HEAD isn't on a branch");
  }
  if (strlen(git_reference_name(head)) >= out_size) {
    git_reference_free(head);
    return tig__fail(TIG_ERROR_BUFFER_TOO_SMALL, context, "the branch name is too long");
  }
  strcpy(out, git_reference_name(head));
  git_oid_cpy(tip, git_reference_target(head));
  git_reference_free(head);
  return TIG_OK;
}

/* the remote's ref of that name, or NULL */
static const git_remote_head *tig_find_head(const git_remote_head **heads, size_t count, const char *name) {
  size_t i;

  for (i = 0; i < count; ++i) {
    if (strcmp(heads[i]->name, name) == 0) {
      return heads[i];
    }
  }
  return 0;
}

typedef struct tig_refspecs {
  char **items;
  size_t count;
  size_t capacity;
} tig_refspecs;

static int tig_refspecs_add(tig_refspecs *specs, const char *name) {
  size_t length = 2 * strlen(name) + 2;
  char *spec;

  if (specs->count == specs->capacity) {
    size_t capacity = specs->capacity == 0 ? 8 : 2 * specs->capacity;
    char **items = (char **)realloc(specs->items, capacity * sizeof(*items));

    if (items == 0) {
      return -1;
    }
    specs->items = items;
    specs->capacity = capacity;
  }
  spec = (char *)malloc(length);
  if (spec == 0) {
    return -1;
  }
  /* no leading '+': never forced */
  snprintf(spec, length, "%s:%s", name, name);
  specs->items[specs->count++] = spec;
  return 0;
}

static void tig_refspecs_free(tig_refspecs *specs) {
  size_t i;

  for (i = 0; i < specs->count; ++i) {
    free(specs->items[i]);
  }
  free(specs->items);
}

/* adds a refspec for each signature tag the remote lacks; sets *clash to one it has with another value */
static tig_status tig_plan_tags(tig_repository *repository, const git_remote_head **heads, size_t count,
                                tig_refspecs *specs, char *clash, size_t clash_size, const char *context) {
  git_strarray names = {0};
  size_t i;
  tig_status result = TIG_OK;

  clash[0] = '\0';
  if (git_tag_list_match(&names, TIG_SIGNATURE_TAG_PREFIX "*", repository->git) != 0) {
    return tig__fail_git(context);
  }
  for (i = 0; i < names.count && result == TIG_OK; ++i) {
    char full[512];
    git_oid local;
    const git_remote_head *remote_head;

    if (snprintf(full, sizeof(full), "refs/tags/%s", names.strings[i]) >= (int)sizeof(full)) {
      continue;
    }
    if (git_reference_name_to_id(&local, repository->git, full) != 0) {
      result = tig__fail_git(context);
      break;
    }
    remote_head = tig_find_head(heads, count, full);
    if (remote_head == 0) {
      if (tig_refspecs_add(specs, full) != 0) {
        result = tig__fail(TIG_ERROR_GIT, context, "out of memory");
      }
    } else if (!git_oid_equal(&remote_head->oid, &local) && clash[0] == '\0') {
      snprintf(clash, clash_size, "%s", full);
    }
  }
  git_strarray_dispose(&names);
  return result;
}

tig_status tig_push(tig_repository *repository, const tig_remote_options *options) {
  tig_remote_call call;
  git_remote_callbacks callbacks;
  git_push_options push_options;
  git_remote *remote = 0;
  const git_remote_head **heads = 0;
  const git_remote_head *remote_branch;
  tig_refspecs specs = {0};
  git_strarray refspecs;
  char branch[512];
  char clash[512];
  git_oid tip;
  tig_status result;
  int error;

  result = tig_remote_begin(repository, options, "tig_push", &call, &callbacks, &remote);
  if (result != TIG_OK) {
    git_remote_free(remote);
    return result;
  }
  result = tig_current_branch(repository, branch, sizeof(branch), &tip, call.context);
  if (result == TIG_ERROR_NOT_FOUND) {
    git_remote_free(remote);
    return TIG_OK; /* nothing to push yet */
  }

  if (result == TIG_OK) {
    error = git_remote_connect(remote, GIT_DIRECTION_PUSH, &callbacks, 0, 0);
    if (error != 0) {
      result = tig_fail_remote(&call, error);
    }
  }
  if (result == TIG_OK) {
    size_t count = 0;

    if (git_remote_ls(&heads, &count, remote) != 0) {
      result = tig_fail_remote(&call, -1);
    }
    remote_branch = result == TIG_OK ? tig_find_head(heads, count, branch) : 0;
    if (result == TIG_OK && remote_branch != 0 && !git_oid_equal(&remote_branch->oid, &tip)) {
      git_odb *odb = 0;
      int known = git_repository_odb(&odb, repository->git) == 0 && git_odb_exists(odb, &remote_branch->oid);

      git_odb_free(odb);
      /* a commit we don't have can't be one of ours */
      if (!known || git_graph_descendant_of(repository->git, &tip, &remote_branch->oid) != 1) {
        result = tig__fail(TIG_ERROR_REJECTED, call.context,
                           "the remote's branch has commits that aren't here, so it can't be fast-forwarded");
      }
    }
    if (result == TIG_OK && (remote_branch == 0 || !git_oid_equal(&remote_branch->oid, &tip)) &&
        tig_refspecs_add(&specs, branch) != 0) {
      result = tig__fail(TIG_ERROR_GIT, call.context, "out of memory");
    }
    if (result == TIG_OK) {
      result = tig_plan_tags(repository, heads, count, &specs, clash, sizeof(clash), call.context);
    }
    if (result == TIG_OK && clash[0] != '\0') {
      result = tig__fail(TIG_ERROR_REJECTED, "tig_push: the remote has another signature tag of the same name", clash);
    }
  }

  if (result == TIG_OK && specs.count > 0) {
    refspecs.strings = specs.items;
    refspecs.count = specs.count;
    if (git_push_options_init(&push_options, GIT_PUSH_OPTIONS_VERSION) != 0) {
      result = tig__fail_git(call.context);
    } else {
      push_options.callbacks = callbacks;
      error = git_remote_push(remote, &refspecs, &push_options);
      if (error != 0) {
        result = tig_fail_remote(&call, error);
      } else if (call.refused[0] != '\0') {
        /* e.g. someone pushed between our look and our push */
        result = tig__fail(TIG_ERROR_REJECTED, "tig_push: the remote refused", call.refused);
      }
    }
  }

  if (remote != 0 && git_remote_connected(remote)) {
    git_remote_disconnect(remote);
  }
  git_remote_free(remote);
  tig_refspecs_free(&specs);
  return result;
}

tig_status tig_fetch(tig_repository *repository, const tig_remote_options *options) {
  tig_remote_call call;
  git_remote_callbacks callbacks;
  git_fetch_options fetch_options;
  git_remote *remote = 0;
  const git_remote_head **heads = 0;
  size_t count = 0;
  char branch[512];
  char spec_branch[1200];
  char spec_tags[256];
  char *items[2];
  git_strarray refspecs;
  git_oid tip;
  tig_status result;
  int error;

  if (options != 0 && !tig_is_remote_name(options->name)) {
    return tig__fail(TIG_ERROR_INVALID_ARGUMENT, "tig_fetch",
                     "the remote needs a name of 1 to 64 letters, digits and '-'");
  }
  result = tig_remote_begin(repository, options, "tig_fetch", &call, &callbacks, &remote);
  if (result != TIG_OK) {
    git_remote_free(remote);
    return result;
  }
  result = tig_current_branch(repository, branch, sizeof(branch), &tip, call.context);
  if (result == TIG_ERROR_NOT_FOUND) {
    /* an unborn branch still has a name */
    git_reference *head = 0;

    result = TIG_OK;
    if (git_reference_lookup(&head, repository->git, "HEAD") != 0 ||
        git_reference_type(head) != GIT_REFERENCE_SYMBOLIC ||
        strlen(git_reference_symbolic_target(head)) >= sizeof(branch)) {
      result = tig__fail(TIG_ERROR_INVALID_ARGUMENT, call.context, "HEAD isn't on a branch");
    } else {
      strcpy(branch, git_reference_symbolic_target(head));
    }
    git_reference_free(head);
  }

  if (result == TIG_OK) {
    error = git_remote_connect(remote, GIT_DIRECTION_FETCH, &callbacks, 0, 0);
    if (error != 0 || git_remote_ls(&heads, &count, remote) != 0) {
      result = tig_fail_remote(&call, error);
    }
  }
  if (result == TIG_OK) {
    refspecs.strings = items;
    refspecs.count = 0;
    if (tig_find_head(heads, count, branch) != 0) {
      snprintf(spec_branch, sizeof(spec_branch), "+%s:" TIG_REMOTE_REFS "%s/heads/%s", branch, options->name,
               branch + strlen("refs/heads/"));
      items[refspecs.count++] = spec_branch;
    }
    snprintf(spec_tags, sizeof(spec_tags), "+" TIG_SIGNATURE_REF_PREFIX "*:" TIG_REMOTE_REFS "%s/tags/"
             TIG_SIGNATURE_TAG_PREFIX "*", options->name);
    items[refspecs.count++] = spec_tags;

    if (git_fetch_options_init(&fetch_options, GIT_FETCH_OPTIONS_VERSION) != 0) {
      result = tig__fail_git(call.context);
    } else {
      fetch_options.callbacks = callbacks;
      fetch_options.download_tags = GIT_REMOTE_DOWNLOAD_TAGS_NONE;
      fetch_options.update_fetchhead = 0;
      fetch_options.prune = GIT_FETCH_NO_PRUNE;
      error = git_remote_fetch(remote, &refspecs, &fetch_options, "tig_fetch");
      if (error != 0) {
        result = tig_fail_remote(&call, error);
      }
    }
  }

  if (remote != 0 && git_remote_connected(remote)) {
    git_remote_disconnect(remote);
  }
  git_remote_free(remote);
  return result;
}
