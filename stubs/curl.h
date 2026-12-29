/* Lendle contracts for part of libcurl (<curl/curl.h>): which functions
   return memory to free, which take it, and which only borrow. Without
   them, lendle knows nothing about libcurl's functions: they may keep any
   pointer they are given, and what they return is a plain pointer.

   Use it without changing your code:

     lendle app.c -- -include stubs/curl.h

   The handles (CURL *, CURLM *, CURLU *) are libcurl's own memory, which
   lendle never takes to be kept. curl_easy_setopt is left as libcurl
   declares it: a pointer passed in its `...` may be kept (POSTFIELDS,
   WRITEDATA and the like are), so it must be static data or an owner,
   which moves in. Where your code keeps a local alive until the
   transfer is done, say so with `unsafe` before the call. To free an
   owner after curl_easy_cleanup, as libcurl's documentation says, pass it
   as a raw pointer:

     char *raw r = (char *raw)body;
     unsafe curl_easy_setopt(h, CURLOPT_POSTFIELDS, r);
     ...
     curl_easy_cleanup(h);
     unsafe free(r); */
#ifndef LENDLE_STUBS_CURL_H
#define LENDLE_STUBS_CURL_H
#include <curl/curl.h>
#include <lendle.h>

/* What follows only borrows its pointer arguments, unless annotated. */
#pragma lendle borrows

CURL *own curl_easy_init(void);
CURL *own curl_easy_duphandle(CURL *curl);
void curl_easy_cleanup(CURL *own curl);
CURLcode curl_easy_getinfo(CURL *curl, CURLINFO info, ...);
const char *ref(static) curl_easy_strerror(CURLcode code);

/* strings libcurl allocates, for curl_free */
char *own curl_easy_escape(CURL *handle, const char *string, int length);
char *own curl_easy_unescape(CURL *handle, const char *string, int length, int *outlength);
void curl_free(void *own p);

/* a header list: on success the new head owns the old list; on failure
   (NULL) the old list is still yours, so check before replacing it */
struct curl_slist *own curl_slist_append(struct curl_slist *own on_ok list, const char *data);
void curl_slist_free_all(struct curl_slist *own list);

/* the URL API: curl_url_get gives a string to curl_free on success */
CURLU *own curl_url(void);
CURLU *own curl_url_dup(const CURLU *in);
void curl_url_cleanup(CURLU *own handle);
ok_if(CURLUE_OK)
CURLUcode curl_url_get(const CURLU *handle, CURLUPart what, char *own *uninit on_ok part,
                       unsigned int flags);
CURLUcode curl_url_set(CURLU *handle, CURLUPart what, const char *part, unsigned int flags);

/* the multi interface: an easy handle added to a multi handle stays
   yours, and must be removed before it is cleaned up */
CURLM *own curl_multi_init(void);
CURLMcode curl_multi_cleanup(CURLM *own multi_handle);

#endif
