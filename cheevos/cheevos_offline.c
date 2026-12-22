/* Koriki offline achievements (Miyoo Mini). See cheevos_offline.h.
 *
 * Files in RCHEEVOS_OFFLINE_DIR, all written by the app except the last two:
 *   on                 switch
 *   login.json         answer of the server to login2
 *   games/<md5>.json   answer to achievementsets for that hash
 *   unlocks/<id>.json  {"Success":true,"HardcoreUnlocks":[],"Unlocks":[{"ID":n,"When":t},...]}
 *   pending.txt        user achievement game md5 time     (one unlock per line)
 *   missing.txt        md5 of the games that were played and are not in the copy
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <compat/strl.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "cheevos_offline.h"

#define OFFLINE_USER_LEN 64
#define OFFLINE_MAX_PENDING 1000   /* unlocks merged in one session */

static bool offline_active      = false;
static unsigned offline_game_id = 0;

void rcheevos_offline_refresh(void)
{
   offline_active  = access(RCHEEVOS_OFFLINE_DIR "/on", F_OK) == 0;
   offline_game_id = 0;
}

bool rcheevos_offline_active(void)
{
   return offline_active;
}

/* Value of a parameter of the urlencoded post data. Only plain values are
 * needed here (numbers, md5 and RetroAchievements user names). */
static bool offline_param(const char *post, const char *name, char *s, size_t len)
{
   size_t name_len = strlen(name);
   const char *p   = post;

   while (p && *p)
   {
      if (!strncmp(p, name, name_len) && p[name_len] == '=')
      {
         size_t i = 0;
         for (p += name_len + 1; *p && *p != '&'; p++)
         {
            if (i + 1 >= len)
               return false;
            s[i++] = *p;
         }
         s[i] = '\0';
         return i > 0;
      }
      if ((p = strchr(p, '&')))
         p++;
   }
   return false;
}

static bool offline_valid_hash(const char *s)
{
   return strlen(s) == 32 && strspn(s, "0123456789abcdef") == 32;
}

static bool offline_valid_user(const char *s)
{
   return *s && !strpbrk(s, " \t\r\n%");
}

static void offline_reply(rc_client_server_callback_t callback,
      void *callback_data, int status, const char *body)
{
   rc_api_server_response_t response;
   memset(&response, 0, sizeof(response));
   response.body             = body;
   response.body_length      = body ? strlen(body) : 0;
   response.http_status_code = status;
   callback(&response, callback_data);
}

/* File contents, NUL terminated, or NULL */
static char *offline_read(const char *path)
{
   void *buf   = NULL;
   int64_t len = 0;
   /* not every file exists: check first, filestream logs an error otherwise */
   if (access(path, R_OK) != 0 || !filestream_read_file(path, &buf, &len))
      return NULL;
   if (len <= 0)
   {
      free(buf);
      return NULL;
   }
   return (char*)buf;
}

/* Makes sure a file and its directory entry reached the card: the console can
 * be switched off at any moment. */
static bool offline_sync(const char *path)
{
   bool ok = false;
   int fd  = open(path, O_RDWR);
   if (fd >= 0)
   {
      ok = fsync(fd) == 0;
      close(fd);
   }
   if (!ok || (fd = open(RCHEEVOS_OFFLINE_DIR, O_RDONLY)) < 0)
      return false;
   ok = fsync(fd) == 0 || errno == EINVAL;
   close(fd);
   return ok;
}

/* Appends one line and makes sure it was saved */
static bool offline_append(const char *path, const char *line)
{
   bool ok;
   FILE *f = fopen(path, "ab");
   if (!f)
      return false;
   /* a line cut by a power loss must not swallow this one */
   ok = fseek(f, 0, SEEK_END) == 0;
   if (ok && ftell(f) > 0)
   {
      FILE *r = fopen(path, "rb");
      int c   = '\n';
      if (r)
      {
         if (fseek(r, -1, SEEK_END) == 0)
            c = fgetc(r);
         fclose(r);
      }
      if (c != '\n')
         ok = fputc('\n', f) != EOF;
   }
   ok = ok && fputs(line, f) != EOF;
   if (fclose(f) != 0)
      ok = false;
   return ok && offline_sync(path);
}

/* Game of a hash, 0 when it is not in the copy */
static unsigned offline_game_of(const char *hash)
{
   static const char key[] = "\"GameId\":";
   char path[256];
   char *body;
   const char *p;
   unsigned id = 0;

   if (!offline_valid_hash(hash))
      return 0;
   snprintf(path, sizeof(path), RCHEEVOS_OFFLINE_DIR "/games/%s.json", hash);
   if ((body = offline_read(path)))
   {
      if ((p = strstr(body, key)))
         id = (unsigned)strtoul(p + STRLEN_CONST("\"GameId\":"), NULL, 10);
      free(body);
   }
   return id;
}

/* true if this unlock is already waiting to be sent */
static bool offline_is_pending(const char *user, unsigned id)
{
   char line[256];
   char luser[OFFLINE_USER_LEN];
   char hash[40];
   unsigned lid, game;
   long when;
   bool found = false;
   FILE *f    = fopen(RCHEEVOS_OFFLINE_DIR "/pending.txt", "rb");

   if (!f)
      return false;
   while (!found && fgets(line, sizeof(line), f))
      /* only whole lines: a cut one is not sent by the app */
      found = strchr(line, '\n')
            && sscanf(line, "%63s %u %u %39s %ld", luser, &lid, &game, hash, &when) == 5
            && offline_valid_hash(hash) && lid == id && !strcasecmp(luser, user);
   fclose(f);
   return found;
}

/* a disc change asks for the game of the new disc */
static void offline_resolve(const char *post, rc_client_server_callback_t callback,
      void *callback_data)
{
   char hash[40];
   char body[64];
   unsigned id = 0;
   if (offline_param(post, "m", hash, sizeof(hash)))
      id = offline_game_of(hash);
   snprintf(body, sizeof(body), "{\"Success\":true,\"GameID\":%u}", id);
   offline_reply(callback, callback_data, 200, body);
}

static void offline_login(const char *post, rc_client_server_callback_t callback,
      void *callback_data)
{
   char user[OFFLINE_USER_LEN];
   char *body = offline_read(RCHEEVOS_OFFLINE_DIR "/login.json");
   const char *p;
   bool ok    = false;

   /* the copy belongs to one account */
   if (body && offline_param(post, "u", user, sizeof(user))
         && (p = strstr(body, "\"User\":\"")))
   {
      size_t len = strlen(user);
      p         += STRLEN_CONST("\"User\":\"");
      ok         = !strncasecmp(p, user, len) && p[len] == '"';
   }

   if (ok)
      offline_reply(callback, callback_data, 200, body);
   else
      /* no "Code" here: an invalid_credentials code would erase the token */
      offline_reply(callback, callback_data, 200,
            "{\"Success\":false,\"Error\":\"No offline data for this account\"}");
   free(body);
}

static void offline_game(const char *post, rc_client_server_callback_t callback,
      void *callback_data)
{
   char hash[40];
   char path[256];
   char *body = NULL;

   if (offline_param(post, "m", hash, sizeof(hash)) && offline_valid_hash(hash))
   {
      snprintf(path, sizeof(path), RCHEEVOS_OFFLINE_DIR "/games/%s.json", hash);
      if (!(body = offline_read(path)))
      {
         /* tell the app which game was played without data (once) */
         char *missing = offline_read(RCHEEVOS_OFFLINE_DIR "/missing.txt");
         if (!missing || !strstr(missing, hash))
         {
            strlcat(hash, "\n", sizeof(hash));
            offline_append(RCHEEVOS_OFFLINE_DIR "/missing.txt", hash);
         }
         free(missing);
      }
   }

   if (body)
      offline_reply(callback, callback_data, 200, body);
   else
      /* what the server answers to an unknown hash */
      offline_reply(callback, callback_data, 404,
            "{\"Success\":false,\"Status\":404,\"Code\":\"not_found\",\"Error\":\"Unknown game.\"}");
   free(body);
}

/* Unlocks of the server copy plus the ones still waiting to be sent */
static void offline_session(const char *post, rc_client_server_callback_t callback,
      void *callback_data)
{
   static const char key[] = "\"Unlocks\":[";
   char user[OFFLINE_USER_LEN];
   char value[16];
   char path[256];
   char line[256];
   char *base, *body, *list;
   size_t size, pos;
   unsigned count = 0;
   FILE *f;

   offline_game_id = 0;
   if (     !offline_param(post, "g", value, sizeof(value))
         || !offline_param(post, "u", user, sizeof(user))
         || !(offline_game_id = (unsigned)strtoul(value, NULL, 10)))
   {
      offline_reply(callback, callback_data, 200,
            "{\"Success\":false,\"Error\":\"Bad request\"}");
      return;
   }

   snprintf(path, sizeof(path), RCHEEVOS_OFFLINE_DIR "/unlocks/%u.json", offline_game_id);
   base = offline_read(path);
   if (!base || !strstr(base, key))
   {
      free(base);
      base = strdup("{\"Success\":true,\"HardcoreUnlocks\":[],\"Unlocks\":[]}");
   }
   size = base ? strlen(base) + OFFLINE_MAX_PENDING * 48 + 1 : 0;
   body = base ? (char*)malloc(size) : NULL;
   if (!body)
   {
      free(base);
      offline_reply(callback, callback_data, RC_API_SERVER_RESPONSE_CLIENT_ERROR, NULL);
      return;
   }

   list = strstr(base, key) + STRLEN_CONST("\"Unlocks\":[");
   pos  = (size_t)(list - base);
   memcpy(body, base, pos);

   if ((f = fopen(RCHEEVOS_OFFLINE_DIR "/pending.txt", "rb")))
   {
      while (count < OFFLINE_MAX_PENDING && fgets(line, sizeof(line), f))
      {
         char luser[OFFLINE_USER_LEN];
         unsigned id, game;
         long when;
         if (     sscanf(line, "%63s %u %u %*32s %ld", luser, &id, &game, &when) == 4
               && id && when > 0
               && game == offline_game_id
               && !strcasecmp(luser, user))
         {
            pos += snprintf(body + pos, size - pos,
                  "{\"ID\":%u,\"When\":%ld},", id, when);
            count++;
         }
      }
      fclose(f);
   }
   if (count && *list == ']')
      pos--;               /* nothing follows: drop the last comma */
   strlcpy(body + pos, list, size - pos);

   offline_reply(callback, callback_data, 200, body);
   free(body);
   free(base);
}

static void offline_award(const char *post, rc_client_server_callback_t callback,
      void *callback_data, rc_client_t *client)
{
   char user[OFFLINE_USER_LEN];
   char hash[40];
   char value[16];
   char line[256];
   unsigned id, game;
   unsigned left = 1;
   time_t when   = time(NULL);
   const rc_client_user_t *info;
   rc_client_user_game_summary_t summary;

   if (     !offline_param(post, "u", user, sizeof(user)) || !offline_valid_user(user)
         || !offline_param(post, "m", hash, sizeof(hash)) || !offline_valid_hash(hash)
         || !offline_param(post, "a", value, sizeof(value))
         || !(id = (unsigned)strtoul(value, NULL, 10))
         || (offline_param(post, "h", value, sizeof(value)) && value[0] != '0'))
   {
      offline_reply(callback, callback_data, 200,
            "{\"Success\":false,\"Error\":\"Unlock not valid offline\"}");
      return;
   }

   /* a disc that is not in the copy: the game is the loaded one, or unknown (0)
    * if it was closed. The server only needs the achievement. */
   if (!(game = offline_game_of(hash)))
   {
      const rc_client_game_t *loaded = rc_client_get_game_info(client);
      if (loaded && loaded->hash && !strcmp(loaded->hash, hash))
         game = offline_game_id;
   }

   /* a repeated attempt says how long ago the achievement was unlocked */
   if (offline_param(post, "o", value, sizeof(value)))
      when -= (time_t)strtoul(value, NULL, 10);

   snprintf(line, sizeof(line), "%s %u %u %s %ld\n",
         user, id, game, hash, (long)when);
   if (!(offline_is_pending(user, id)
         ? offline_sync(RCHEEVOS_OFFLINE_DIR "/pending.txt")
         : offline_append(RCHEEVOS_OFFLINE_DIR "/pending.txt", line)))
   {
      /* not saved (card full or read only): rc_client warns and tries again */
      offline_reply(callback, callback_data,
            RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR, NULL);
      return;
   }

   memset(&summary, 0, sizeof(summary));
   /* A repeated attempt can arrive after closing the game or with another one.
    * 0 left means "game completed", so it is only said for the current game. */
   if (game == offline_game_id && rc_client_get_game_info(client))
   {
      rc_client_get_user_game_summary(client, &summary);
      left = summary.num_core_achievements > summary.num_unlocked_achievements
            ? summary.num_core_achievements - summary.num_unlocked_achievements : 0;
   }
   info = rc_client_get_user_info(client);
   snprintf(line, sizeof(line),
         "{\"Success\":true,\"Score\":%u,\"SoftcoreScore\":%u,"
         "\"AchievementID\":%u,\"AchievementsRemaining\":%u}",
         info ? info->score : 0, info ? info->score_softcore : 0, id, left);
   offline_reply(callback, callback_data, 200, line);
}

void rcheevos_offline_server_call(const rc_api_request_t* request,
   rc_client_server_callback_t callback, void* callback_data, rc_client_t* client)
{
   char type[32];
   const char *post = request->post_data;

   if (!post || !offline_param(post, "r", type, sizeof(type)))
      type[0] = '\0';

   if (!strcmp(type, "login2"))
      offline_login(post, callback, callback_data);
   else if (!strcmp(type, "achievementsets"))
      offline_game(post, callback, callback_data);
   else if (!strcmp(type, "startsession"))
      offline_session(post, callback, callback_data);
   else if (!strcmp(type, "awardachievement"))
      offline_award(post, callback, callback_data, client);
   else if (!strcmp(type, "gameid"))
      offline_resolve(post, callback, callback_data);
   else if (!strcmp(type, "ping"))
      offline_reply(callback, callback_data, 200, "{\"Success\":true}");
   else
      offline_reply(callback, callback_data, 200,
            "{\"Success\":false,\"Error\":\"Not available offline\"}");
}
