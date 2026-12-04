#include "stdio.h"
#include "string.h"
#include "stdint.h"
#include "stdarg.h"
#include "time.h"

#include "sys/stat.h"
#include "linux/limits.h"

#include "sqlite3.h"

void db_sqlite3_logger(void *p, int code, const char *msg) {
  fprintf(stderr, "sqlite3: %s (%d)\n", msg, code);
}

int db_sqlite3_handle_busy(void *userdata, int count) {
  if (count >= 10) return 0;
  /* 200 - 999 ms */
  long int ms = 200 + rand() % 800;
  struct timespec ts = { .tv_nsec = ms * 1000000L };
  nanosleep(&ts, NULL);
  return 1;
}

void db_logerror(const char *format, ...) {
  va_list args; va_start(args, format);
  fprintf(stderr, "db: "); vfprintf(stderr, format, args); fprintf(stderr, "\n");
  va_end(args);
}

int db_mkfiledirs(const char *pathname) {
  static char path[PATH_MAX];
  size_t len = strlen(pathname);
  if (len + 1 > sizeof(path)) return 0;
  memcpy(path, pathname, len + 1);

  struct stat st = {};
  char *p = path;
  /* skip leading slashes */
  while (*p == '/') ++p;
  for (char *end = path + len; p < end; ++p) {
    if (*p != '/') continue;
    *p = 0;
    if (!stat(path, &st)) {
      if (!S_ISDIR(st.st_mode)) {
        db_logerror("mkfiledirs: ancestor %s is not a dir", path);
        return 0;
      }
    }
    else if (mkdir(path, 0755)) {
      db_logerror("mkfiledirs: failed for %s: %d", path, errno);
      return 0;
    }
    *p = '/';
    while (*p == '/') ++p;
  }
  return 1;
}

int db_stmt_step(sqlite3_stmt *stmt) {
  int status = sqlite3_step(stmt);
  if (status == SQLITE_ROW) return 1;
  if (status != SQLITE_DONE)
    db_logerror("sqlite_step: %s (%d)", sqlite3_errstr(status), status);
  return 0;
}

int db_stmt_fini(sqlite3_stmt *stmt) {
  if (sqlite3_stmt_busy(stmt))
    while (db_stmt_step(stmt)) {};
  int status = sqlite3_finalize(stmt);
  if (status != SQLITE_OK) {
    db_logerror("sqlite3_finalize: %s (%d)", sqlite3_errstr(status), status);
    return 0;
  }
  return 1;
}

sqlite3_stmt *db_stmt_va(sqlite3 *db, const char *sql, const char *spec, va_list args) {
  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL)) return NULL;

  if (!spec) return stmt;

  int pos = 1;
  for (const char *p = spec; *p; ++p) {
    switch(*p) {
    case 'i': sqlite3_bind_int(stmt, pos++, va_arg(args, int)); break;
    case 'I': sqlite3_bind_int64(stmt, pos++, va_arg(args, int64_t)); break;
    case 's': sqlite3_bind_text(stmt, pos++, va_arg(args, const char *), -1, NULL); break;
    default: break;
    }
  }

  return stmt;
}

sqlite3_stmt *db_stmt(sqlite3 *db, const char *sql, const char *spec, ...) {
  va_list args; va_start(args, spec);
  sqlite3_stmt *stmt = db_stmt_va(db, sql, spec, args);
  va_end(args);
  return stmt;
}

void db_stmt_columns_va(sqlite3_stmt *stmt, const char *spec, va_list args) {
  if (!spec) return;

  int pos = 0;
  for (const char *p = spec; *p; ++p) {
    switch (*p) {
    case 'i': *va_arg(args, int *) = sqlite3_column_int(stmt, pos++); break;
    case 'I': *va_arg(args, int64_t *) = sqlite3_column_int64(stmt, pos++); break;
    case 's': *va_arg(args, const char **) = (char *) sqlite3_column_text(stmt, pos++); break;
    default: break;
    }
  }
}

void db_stmt_columns(sqlite3_stmt *stmt, const char *spec, ...) {
  va_list args; va_start(args, spec);
  db_stmt_columns_va(stmt, spec, args);
  va_end(args);
}

int db_stmt_next(sqlite3_stmt *stmt, const char *spec, ...) {
  if (!db_stmt_step(stmt)) return 0;
  va_list args; va_start(args, spec);
  db_stmt_columns_va(stmt, spec, args);
  va_end(args);
  return 1;
}

int db_stmt_next_or_fini(sqlite3_stmt *stmt, const char *spec, ...) {
  if (db_stmt_step(stmt)) {
    va_list args; va_start(args, spec);
    db_stmt_columns_va(stmt, spec, args);
    va_end(args);
    return 1;
  }
  db_stmt_fini(stmt);
  return 0;
}

int db_fini_query(sqlite3_stmt **stmt) {
  if (!stmt || !*stmt) return 0;
  sqlite3_stmt *s = *stmt; *stmt = NULL;
  return db_stmt_fini(s);
}


/* in sqlite3, integer primary key implies ROWID, a simplified version of autoincrement */
const char *db_initsql =
  "create table if not exists pm("
  "  pm_id integer primary key not null,"
  "  pm_name text not null);"
  "create table if not exists pkg("
  "  pkg_id integer primary key not null,"
  "  pm_id integer not null,"
  "  pkg_name text not null,"
  "  pkg_exist boolean not null,"
  "  pkg_ignored boolean not null);"
  "create table if not exists exe("
  "  exe_id integer primary key not null,"
  "  exe_path text not null,"
  "  exe_exist boolean not null,"
  "  exe_ignored boolean not null,"
  "  pkg_id integer);"
  "create table if not exists file("
  "  file_path text primary key not null,"
  "  exe_id_create integer not null,"
  "  file_time_create integer not null,"
  "  file_exist boolean not null,"
  "  exe_id_delete integer,"
  "  file_time_delete integer);"
  "pragma journal_mode = WAL;";

int db_close(sqlite3 *db) {
  return sqlite3_close_v2(db) == SQLITE_OK;
}

sqlite3 *db_open(const char *pathname, int create) {
  if (!pathname) return NULL;
  if (create) db_mkfiledirs(pathname);

  int open_flags = SQLITE_OPEN_READWRITE;
  if (create) open_flags |= SQLITE_OPEN_CREATE;

  sqlite3 *db = NULL;
  if (sqlite3_open_v2(pathname, &db, open_flags, NULL)) {
    db_logerror("failed to open sqlite database %s", pathname);
    return NULL;
  }

  if (sqlite3_busy_handler(db, db_sqlite3_handle_busy, NULL)) {
    db_logerror("failed to setup sqlite3 busy handler");
    db_close(db);
    return NULL;
  }

  char *sqlerr = NULL;
  if (sqlite3_exec(db, db_initsql, NULL, NULL, &sqlerr)) {
    db_logerror("failed to init database: %s", sqlerr);
    sqlite3_free(sqlerr);
    db_close(db);
    return NULL;
  }

  return db;
}


int db_exec(sqlite3 *db, const char *sql, const char *spec, ...) {
  int rows = 1;
  va_list args; va_start(args, spec);
  sqlite3_stmt *stmt = db_stmt_va(db, sql, spec, args);
  if (!stmt) return 0;
  while (db_stmt_step(stmt)) ++rows;
  if (!db_stmt_fini(stmt)) return 0;
  return 1;
}

int db_eval_int_bystr(sqlite3 *db, const char *sql, const char *string) {
  int i = 0;
  sqlite3_stmt *stmt = NULL;
  if (!sqlite3_prepare_v2(db, sql, -1, &stmt, NULL)) {
    sqlite3_bind_text(stmt, 1, string, -1, NULL);
    while (db_stmt_step(stmt)) {
      int val = sqlite3_column_int(stmt, 0);
      if (i) db_logerror("db_eval_int_bystr: duplicated results (%d, %d) received [%s]",
        i, val, sql);
      i = val;
    }
    if (!db_stmt_fini(stmt)) return 0;
  }
  return i;
}

int db_eval_int(sqlite3 *db, const char *sql, const char *spec, ...) {
  int i = 0, final_ok = 0;
  va_list args; va_start(args, spec);

  sqlite3_stmt *stmt = db_stmt_va(db, sql, spec, args);
  if (stmt) {
    while (db_stmt_step(stmt)) {
      int val = sqlite3_column_int(stmt, 0);
      if (i) db_logerror("db_eval_int: duplicated results (%d, %d) received [%s]",
        i, val, sql);
      i = val;
    }
    final_ok = db_stmt_fini(stmt);
  }

  va_end(args);
  if (!final_ok) return 0;
  return i;
}

int db_eval(sqlite3 *db, const char *sql, const char *spec, ...) {
  int rows = 0, final_ok = 0;
  va_list args; va_start(args, spec);

  sqlite3_stmt *stmt = db_stmt_va(db, sql, spec, args);
  if (stmt) {
    const char *out_spec = va_arg(args, const char *);

    /* only runs once so no need to reset args */
    if (db_stmt_step(stmt))
      { db_stmt_columns_va(stmt, out_spec, args); ++rows; }
    final_ok = db_stmt_fini(stmt);
  }

  va_end(args);
  if (!final_ok) return 0;
  return rows;
}

/* transactions */

int db_begin(sqlite3 *db) {
  return sqlite3_exec(db, "begin transaction;", NULL, NULL, NULL) == SQLITE_OK;
}

int db_end(sqlite3 *db) {
  return sqlite3_exec(db, "end transaction;", NULL, NULL, NULL) == SQLITE_OK;
}

// int db_has_file(sqlite3 *db, const char *pathname) {
//   return db_eval_int_bystr("select count(file_path) from file where file_path = ? limit 1;", pathname) > 0;
// }

// int db_eval_file_byexe(sqlite3 *db, int exe_id) {
//   return db_eval_int_bystr(db, "select id from exe where exe_path = ?;", pathname);
// }

/* pm */

int db_find_pm_byname(sqlite3 *db, const char *name) {
  return db_eval_int_bystr(db, "select pm_id from pm where pm_name = ?;", name);
}

int db_add_pm(sqlite3 *db, const char *name) {
  int pm_id = db_find_pm_byname(db, name);
  if (!pm_id) pm_id = db_eval_int_bystr(db, "insert into pm(pm_name) values(?1) returning pm_id;", name);
  return pm_id;
}

/* pkg */

int db_find_pkg_byexe(sqlite3 *db, const char *exe_path) {
  return db_eval_int_bystr(db, "select exe.pkg_id from exe left join pkg on pkg.id = exe.pkg_id where exe.exe_path = ?;", exe_path);
}

int db_find_pkg_bypmpkgname(sqlite3 *db, int pm_id, const char *pkg_name) {
  return db_eval_int(db, "select pkg_id from pkg where pm_id = ? and pkg_name = ?;", "is", pm_id, pkg_name);
}

int db_find_pkg_bypmnamepkgname(sqlite3 *db, const char *pm_name, const char *pkg_name) {
  return db_eval_int(db,
    "select pkg_id from pkg left join pm on pm.pm_id = pkg.pm_id"
    "  where pm.pm_name = ? and pkg.pkg_name = ?;", "ss", pm_name, pkg_name);
}

int db_add_pkg(sqlite3 *db, int pm_id, const char *pkg_name) {
  int pkg_id = db_find_pkg_bypmpkgname(db, pm_id, pkg_name);
  if (pkg_id) return pkg_id;
  return db_eval_int(db, "insert into pkg(pm_id, pkg_name, pkg_exist, pkg_ignored) values(?, ?, true, false) returning pkg_id;", "is", pm_id, pkg_name);
}

int db_set_pkg_exist(sqlite3 *db, int pkg_id, int exist) {
  return db_eval_int(db, "update pkg set pkg_exist = ?2 where pkg_id = ?1 returning pkg_id;", "ii", pkg_id, exist > 0);
}

int db_set_pkg_ignored(sqlite3 *db, int pkg_id, int ignored) {
  return db_eval_int(db, "update pkg set pkg_ignored = ?2 where pkg_id = ?1 returning pkg_id;", "ii", pkg_id, ignored);
}

/* an automatic transaction will be triggered */
/*
  from SQLite:
  Any command that accesses the database will automatically start a
  transaction if one is not already in effect. Automatically started
  transactions are committed when the last SQL statement finishes.
*/
int db_del_pkg_updateexe(sqlite3 *db, int pkg_id) {
  return db_eval_int(db,
    "update exe set pkg_id = NULL where pkg_id = ?1;"
    "delete from pkg where pkg_id = ?1;",
    "i", pkg_id);
}

/* exe */

int db_find_exe_bypath(sqlite3 *db, const char *exe_path) {
  return db_eval_int_bystr(db, "select exe_id from exe where exe_path = ?;", exe_path);
}

int db_add_exe(sqlite3 *db, const char *pathname) {
  int exe_id = db_find_exe_bypath(db, pathname);
  if (!exe_id) exe_id = db_eval_int_bystr(db, "insert into exe(exe_path, exe_exist, exe_ignored, pkg_id) values(?, true, false, null) returning exe_id;", pathname);
  return exe_id;
}

int db_get_exe_ignored(sqlite3 *db, int exe_id) {
  /* defaults to 0 on failure */
  return db_eval_int(db, "select exe_ignored from exe where exe_id = ?;", "i", exe_id);
}

int db_get_exe_pkg(sqlite3 *db, int exe_id) {
  return db_eval_int(db, "select pkg_id from exe where exe_id = ?;", "i", exe_id);
}

int db_check_exe_ignored(sqlite3 *db, int exe_id) {
  int exe_ignored = 0, pkg_ignored = 0;
  if (!db_eval(db, "select exe_ignored, pkg_ignored from exe left join pkg on pkg.pkg_id = exe.pkg_id where exe_id = ?;",
    "i", exe_id, "ii", &exe_ignored, &pkg_ignored))
    return 0;
  return exe_ignored || pkg_ignored;
}

int db_check_exe_exist(sqlite3 *db, int exe_id) {
  return db_eval_int(db,
    "select exe.exe_id from exe left join pkg on pkg.pkg_id = exe.pkg_id"
    "  where exe_id = ? and exe.exe_exist and coalesce(pkg.pkg_exist, true)",
    "i", exe_id);
}

int db_set_exe_exist(sqlite3 *db, int exe_id, int exist) {
  return db_eval_int(db, "update exe set exe_exist = ?2 where exe_id = ?1 returning exe_id;", "ii", exe_id, exist > 0);
}

int db_set_exe_ignored(sqlite3 *db, int exe_id, int ignored) {
  return db_eval_int(db, "update exe set exe_ignored = ?2 where exe_id = ?1 returning exe_id;", "ii", exe_id, ignored);
}

int db_set_exe_pkg(sqlite3 *db, int exe_id, int pkg_id) {
  return db_eval_int(db, "update exe set pkg_id = ?2 where exe_id = ?1 returning exe_id;", "ii", exe_id, pkg_id);
}

int db_del_exefile_byexe(sqlite3 *db, int exe_id) {
  return db_eval_int(db,
    "delete from file where exe_id_create = ?1 or exe_id_delete = ?1;"
    "delete from exe where exe_id = ?1 returning exe_id;",
    "i", exe_id);
}

int db_del_exefile_byexepath(sqlite3 *db, const char *pathname) {
  int exe_id = db_find_exe_bypath(db, pathname);
  if (exe_id) return db_del_exefile_byexe(db, exe_id);
  return 0;
}

struct db_exe_bypkg_query {
  struct { int pkg_id; } args;
  sqlite3_stmt *stmt;

  int exe_id;
};

int db_query_exe_bypkg(sqlite3 *db, struct db_exe_bypkg_query *q) {
  if (!q->stmt) q->stmt = db_stmt(db,
    "select exe.exe_id from exe where exe.pkg_id = ?;",
    "i", q->args.pkg_id);
  if (!q->stmt) return 0;
  return db_stmt_next(q->stmt, "i", &q->exe_id);
}

struct db_exepkgpm_query {
  struct { const char *exe_path, *pkg_name, *pm_name; } args;
  sqlite3_stmt *stmt;

  int exe_id, pkg_id;
  int exe_ignored, pkg_ignored;
  const char *exe_path, *pkg_name, *pm_name;
};

int db_query_exepkgpm(sqlite3 *db, struct db_exepkgpm_query *q) {
    /*
      sqlite3 will mock an automatic index when joining a non-pk column
      for instance,
      | select * from pkg left join exe on exe.pkg_id = pkg.pkg_id;
      where sqlite3 needs to do a full scan on exe to get matched rows
      so optimizations on [pm:]pkg queries are not preferred for now

      https://stackoverflow.com/questions/39128296
    */
  if (!q->stmt) q->stmt = db_stmt(db,
    "select exe.exe_id, exe.exe_path, exe.exe_ignored,"
    "       pkg.pkg_id, pkg.pkg_name, pkg.pkg_ignored,"
    "       pm.pm_name from exe"
    "  left join pkg on pkg.pkg_id = exe.pkg_id"
    "  left join pm on pm.pm_id = pkg.pm_id"
    "  where (?1 is null or ?1 = exe.exe_path) and (?2 is null or ?2 = pkg.pkg_name) and (?3 is null or ?3 = pm.pm_name)"
    "  order by exe.pkg_id;", "sss", q->args.exe_path, q->args.pkg_name, q->args.pm_name);

  if (!q->stmt) return 0;
  return db_stmt_next(q->stmt, "isi isi s",
    &q->exe_id, &q->exe_path, &q->exe_ignored,
    &q->pkg_id, &q->pkg_name, &q->pkg_ignored, &q->pm_name);
}

/* file */

int db_set_file_exist(sqlite3 *db, const char *file_path, int exist, int64_t timestamp) {
  return db_eval_int(db,
    "update file set file_exist = ?2, exe_id_delete = null, file_time_delete = ?3"
    "  where file_path = ?1 returning file_path is not null;",
    "si", file_path, exist > 0, timestamp);
}

int db_record_file_create(sqlite3 *db, const char *file_path, int exe_id, int64_t timestamp) {
  return db_eval_int(db,
    "insert into file(file_path, exe_id_create, file_time_create, file_exist)"
    "  values(?1, ?2, ?3, true)"
    "  on conflict(file_path) do"
    "  update set exe_id_create = ?2, file_time_create = ?3, file_exist = true returning exe_id_create;",
    "siI", file_path, exe_id, timestamp);
}

int db_record_file_delete(sqlite3 *db, const char *file_path, int exe_id, int64_t timestamp) {
  return db_eval_int(db, "update file set file_exist = false, exe_id_delete = ?2, file_time_delete = ?3 where file_path = ?1 returning exe_id_delete;",
    "siI", file_path, exe_id, timestamp);
}

int db_del_file(sqlite3 *db, const char *pathname) {
  return db_eval_int_bystr(db, "delete from file where file_path = ? returning rowid;", pathname) > 0;
}

// int db_del_file_byexe(sqlite3 *db, int exe_id) {
//   return db_eval_int(db,
//     "delete from file where exe_id_create = ?1 or exe_id_delete = ?1;",
//     "i", exe_id);
// }

int db_del_fileexepkg_bypkg(sqlite3 *db, int pkg_id) {
  return db_exec(db,
    "create temp table temp.del_file_bypkg as"
    "  select file_path from file"
    "    left join exe on exe.exe_id = file.exe_id_create or exe.exe_id = file.exe_id_delete"
    "    left join pkg on pkg.pkg_id = exe.pkg_id"
    "    where coalesce(pkg.pkg_id, 0) = ?1;"
    "delete from file where file_path in del_file_bypkg;"
    "drop table temp.del_file_bypkg;"
    "delete from exe where pkg_id = ?1;"
    "delete from pkg where pkg_id = ?1;",
    "i", pkg_id);
}


struct db_fileexepkgpm_all_query {
  struct { int include_nonexist; } args;
  sqlite3_stmt *stmt;

  int file_exist;
  const char *file_path, *exe_path, *pkg_name, *pm_name,
    *delexe_path, *delpkg_name, *delpm_name;
  int64_t file_time_create, file_time_delete;
};

int db_query_fileexepkgpm_all(sqlite3 *db, struct db_fileexepkgpm_all_query *q) {
  if (!q->stmt) q->stmt = db_stmt(db,
    "select file.file_exist, file.file_path, file.file_time_create, file.file_time_delete,"
    "       exe.exe_path, pkg.pkg_name, pm.pm_name,"
    "       delexe.exe_path, delpkg.pkg_name, delpm.pm_name from file"
    "  left join exe on exe.exe_id = file.exe_id_create"
    "  left join pkg on pkg.pkg_id = exe.pkg_id"
    "  left join pm on pm.pm_id = pkg.pm_id"
    "  left join exe delexe on delexe.exe_id = file.exe_id_delete"
    "  left join pkg delpkg on delpkg.pkg_id = delexe.pkg_id"
    "  left join pm delpm on delpm.pm_id = delpkg.pm_id"
    "  where ? or file.file_exist;", "i", q->args.include_nonexist);

  if (!q->stmt) return 0;
  return db_stmt_next(q->stmt, "isII sss sss",
    &q->file_exist, &q->file_path, &q->file_time_create, &q->file_time_delete,
    &q->exe_path, &q->pkg_name, &q->pm_name,
    &q->delexe_path, &q->delpkg_name, &q->delpm_name);
}

// int db_update_file_exist(sqlite3 *db, const char *pathname, int exist) {
//   return db_eval_int_bystr("update file set file_exist = ?2 where file_path = ?1 returning exe_id;") > 0;
// }


// int db_get_exe_pkg(sqlite3 *db, int exe_id) {
//   return db_eval_int(db, "select pkg_id from exe where exe_id = ?", "i", exe_id);
// }

