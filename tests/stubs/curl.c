// stubs/curl.h on code that uses libcurl.
// needs-header: curl/curl.h
// clang-args: -include stubs/curl.h
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>

// curl keeps what curl_easy_setopt is given until the handle is cleaned
// up, so an owner passed through its '...' moves in. Freeing it afterwards
// is a use after move. To free it after curl_easy_cleanup, as curl's
// documentation says, pass it raw (fetch below).
int post(const char *url, const char *body) {
  CURL *h = curl_easy_init();
  if (!h)
    return -1;
  char *buf = strdup(body);
  if (!buf) {
    curl_easy_cleanup(h);
    return -1;
  }
  curl_easy_setopt(h, CURLOPT_URL, url);
  curl_easy_setopt(h, CURLOPT_POSTFIELDS, buf);
  free(buf); // expect-error: use of moved value 'buf'
  CURLcode rc = curl_easy_perform(h);
  curl_easy_cleanup(h);
  return rc;
}

// A local buffer can't move in: curl would keep a pointer to the stack.
int post_local(const char *url) {
  char body[64];
  snprintf(body, sizeof body, "q=%s", url);
  CURL *h = curl_easy_init();
  if (!h)
    return -1;
  curl_easy_setopt(h, CURLOPT_POSTFIELDS, body); // expect-error: may keep the pointers passed in its '...', but this one points to local variable 'body'
  CURLcode rc = curl_easy_perform(h);
  curl_easy_cleanup(h);
  return rc;
}

int fetch(const char *url, const char *body, int quiet) {
  CURL *h = curl_easy_init();
  if (!h)
    return -1;
  char *esc = curl_easy_escape(h, body, 0);
  if (!esc) {
    curl_easy_cleanup(h);
    return -1;
  }
  struct curl_slist *own hdrs = NULL;
  struct curl_slist *n = curl_slist_append(hdrs, "Accept: */*");
  if (n)
    hdrs = n;
  // curl uses these until curl_easy_cleanup, and the caller frees them
  // after: hand curl raw pointers, which lendle doesn't track.
  struct curl_slist *raw hdrs_r = (struct curl_slist *raw)hdrs;
  char *raw esc_r = (char *raw)esc;
  curl_easy_setopt(h, CURLOPT_URL, url);
  unsafe curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs_r);
  unsafe curl_easy_setopt(h, CURLOPT_POSTFIELDS, esc_r);
  CURLcode rc = curl_easy_perform(h);
  long code = 0;
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
  if (quiet)
    return rc; // expect-error: 'h' leaks
  printf("%ld %s\n", code, curl_easy_strerror(rc));
  curl_easy_cleanup(h);
  unsafe curl_slist_free_all(hdrs_r);
  unsafe curl_free(esc_r);
  return 0;
}

// An escaped string is the caller's to free.
int escape_leak(CURL *h, const char *s) {
  char *e = curl_easy_escape(h, s, 0);
  if (!e)
    return -1;
  if (strlen(e) > 100)
    return 1; // expect-error: 'e' leaks
  curl_free(e);
  return 0;
}
