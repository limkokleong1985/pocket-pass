//40_storage_db_core.ino
// ==== Storage (SQLite) ====

static bool db_precheck_sd_rw() {
  // Ensure directory exists
  if (!g_sd.exists(BASE_DIR)) {
    if (!g_sd.mkdir(BASE_DIR)) {
      Serial.printf("[DBCHK] mkdir(%s) FAILED\n", BASE_DIR);
      return false;
    }
  }

  // Check we can write in the directory (NOT the DB file)
  String touchPath = String(BASE_DIR) + "/.touch";
  File f = g_sd.open(touchPath.c_str(), FILE_WRITE);
  if (!f) {
    Serial.printf("[DBCHK] open(%s, FILE_WRITE) FAILED\n", touchPath.c_str());
    return false;
  }
  f.print("ok");
  f.close();

  // Optional cleanup
  g_sd.remove(touchPath.c_str());
  return true;
}

static bool ensureVaultDir() {
  Serial.printf("[SD] ensureVaultDir: exists(%s)=%d\n", BASE_DIR, (int)g_sd.exists(BASE_DIR));
  if (!g_sd.exists(BASE_DIR)) {
    Serial.printf("[SD] mkdir(%s)\n", BASE_DIR);
    if (!g_sd.mkdir(BASE_DIR)) {
      Serial.println("[SD] mkdir failed");
      return false;
    }
  }
  return true;
}

static bool isVaultPresent() {
  bool present = db_is_vault_present();
  Serial.printf("[DB] isVaultPresent -> %d\n", (int)present);
  return present;
}

static bool db_open() {
  if (g_db) return true;

  Serial.printf("[DBCHK] exists(/)=%d\n", (int)g_sd.exists("/"));
  Serial.printf("[DBCHK] exists(%s)=%d\n", BASE_DIR, (int)g_sd.exists(BASE_DIR));

  if (!db_precheck_sd_rw()) {
    Serial.println("[DB] precheck failed (dir/write)");
    return false;
  }

  Serial.printf("[DB] sqlite3_open_v2('%s')\n", DB_PATH);
  int rc = sqlite3_open_v2(DB_PATH, &g_db,
                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                           nullptr);
  if (rc != SQLITE_OK || !g_db) {
    db_log_sqlite_error("sqlite3_open_v2", rc);
    if (g_db) { sqlite3_close(g_db); g_db = nullptr; }
    return false;
  }

  // Leave room for the journal buffer and SQLite pages during writes.
  // The bundled SQLite default reserves 32 KiB for lookaside alone.
  rc = sqlite3_db_config(g_db, SQLITE_DBCONFIG_LOOKASIDE, nullptr, 512, 16);
  if (rc != SQLITE_OK) db_log_sqlite_error("configure lookaside", rc);
  Serial.println("[DB] open OK");

  
  db_exec("PRAGMA foreign_keys=ON;");
  db_exec("PRAGMA journal_mode=WAL;");
  db_exec("PRAGMA synchronous=FULL;");

  return db_init_schema();
}

static void db_close() {
  if (g_db) {
    sqlite3_close(g_db);
    g_db = nullptr;
  }
}

static bool db_exec(const char* sql) {
  char* errmsg = nullptr;
  int rc = sqlite3_exec(g_db, sql, nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    Serial.printf("[DB] exec error rc=%d msg=%s sql=%s\n", rc, errmsg ? errmsg : "", sql);
    if (errmsg) sqlite3_free(errmsg);
    return false;
  }
  return true;
}
static bool db_begin()  { return db_exec("BEGIN TRANSACTION;"); }
static bool db_commit() { return db_exec("COMMIT;"); }
static bool db_rollback(){ return db_exec("ROLLBACK;"); }

static bool db_config_has_column(const char* columnName) {
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(g_db, "PRAGMA table_info(config);", -1, &st, nullptr) != SQLITE_OK) return false;
  bool found = false;
  while (sqlite3_step(st) == SQLITE_ROW) {
    const unsigned char* name = sqlite3_column_text(st, 1);
    if (name && columnName && strcmp(reinterpret_cast<const char*>(name), columnName) == 0) {
      found = true;
      break;
    }
  }
  sqlite3_finalize(st);
  return found;
}

static bool db_config_has_palette_column() {
  return db_config_has_column("palette");
}

static bool db_init_schema() {
  const char* sqls[] = {
    "CREATE TABLE IF NOT EXISTS meta ("
      "version INTEGER,"
      "db_uuid TEXT,"
      "kdf_name TEXT,"
      "kdf_iters INTEGER,"
      "salt1 BLOB,"
      "salt2 BLOB,"
      "verifier_normal_b64 TEXT,"
      "verifier_recovery_b64 TEXT,"
      "vault_wrap_normal_ct_b64 TEXT,"
      "vault_wrap_normal_nonce_b64 TEXT,"
      "vault_wrap_recovery_ct_b64 TEXT,"
      "vault_wrap_recovery_nonce_b64 TEXT"
    ");",
    "CREATE TABLE IF NOT EXISTS config ("
      "uppercase INTEGER,"
      "lowercase INTEGER,"
      "number INTEGER,"
      "symbol INTEGER,"
      "palette INTEGER DEFAULT 0,"
      "invert_menu INTEGER DEFAULT 1,"
      "invert_input INTEGER DEFAULT 0"
    ");",
    "CREATE TABLE IF NOT EXISTS categories ("
      "id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "name TEXT NOT NULL"
    ");",
    "CREATE TABLE IF NOT EXISTS items ("
      "id TEXT PRIMARY KEY,"
      "category_id INTEGER NOT NULL,"
      "label_plain TEXT NOT NULL,"
      "pw_ct_b64 TEXT NOT NULL,"
      "pw_nonce_b64 TEXT NOT NULL,"
      "FOREIGN KEY(category_id) REFERENCES categories(id) ON DELETE CASCADE"
    ");",
    "CREATE TABLE IF NOT EXISTS pw_history ("
      "id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "item_id TEXT NOT NULL,"
      "pw_ct_b64 TEXT NOT NULL,"
      "pw_nonce_b64 TEXT NOT NULL,"
      "ts INTEGER,"
      "FOREIGN KEY(item_id) REFERENCES items(id) ON DELETE CASCADE"
    ");",
    "PRAGMA foreign_keys=ON;",
      "CREATE TABLE IF NOT EXISTS category_meta ("
      "category_id INTEGER PRIMARY KEY,"
      "name_ct_b64 TEXT NOT NULL,"
      "name_nonce_b64 TEXT NOT NULL,"
      "FOREIGN KEY(category_id) REFERENCES categories(id) ON DELETE CASCADE"
    ");",

    "CREATE TABLE IF NOT EXISTS item_meta ("
      "item_id TEXT PRIMARY KEY,"
      "label_ct_b64 TEXT NOT NULL,"
      "label_nonce_b64 TEXT NOT NULL,"
      "FOREIGN KEY(item_id) REFERENCES items(id) ON DELETE CASCADE"
    ");"
  };
  for (auto s : sqls) {
    if (!db_exec(s)) return false;
  }
  return true;
}

static bool db_is_vault_present() {
  if (!db_open()) return false;
  const char* sql = "SELECT COUNT(*) FROM meta;";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) return false;
  int present = 0;
  if (sqlite3_step(st) == SQLITE_ROW) {
    present = sqlite3_column_int(st, 0);
  }
  sqlite3_finalize(st);
  return present > 0;
}

static bool loadMeta() {
  Serial.println("[IO] loadMeta (DB)");
  if (!db_open()) return false;

  const char* sql = "SELECT version, db_uuid, kdf_name, kdf_iters, salt1, salt2, "
                    "verifier_normal_b64, verifier_recovery_b64, "
                    "vault_wrap_normal_ct_b64, vault_wrap_normal_nonce_b64, "
                    "vault_wrap_recovery_ct_b64, vault_wrap_recovery_nonce_b64 "
                    "FROM meta LIMIT 1;";
  sqlite3_stmt* st = nullptr;
  int rc = sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr);
  if (rc != SQLITE_OK) return false;

  if (sqlite3_step(st) == SQLITE_ROW) {
    g_meta.version = (uint32_t)sqlite3_column_int(st, 0);
    g_meta.db_uuid = (const char*)sqlite3_column_text(st, 1);
    g_meta.kdf_name = (const char*)sqlite3_column_text(st, 2);
    g_meta.kdf_iters = (uint32_t)sqlite3_column_int(st, 3);

    const void* s1 = sqlite3_column_blob(st, 4);
    int s1len = sqlite3_column_bytes(st, 4);
    if (s1 && s1len == 16) memcpy(g_meta.kdf_salt1, s1, 16); else { sqlite3_finalize(st); return false; }
    const void* s2 = sqlite3_column_blob(st, 5);
    int s2len = sqlite3_column_bytes(st, 5);
    if (s2 && s2len == 16) memcpy(g_meta.kdf_salt2, s2, 16); else { sqlite3_finalize(st); return false; }

    g_meta.verifier_normal_b64     = (const char*)sqlite3_column_text(st, 6);
    g_meta.verifier_recovery_b64   = (const char*)sqlite3_column_text(st, 7);
    g_meta.vault_wrap_normal_ct_b64 = (const char*)sqlite3_column_text(st, 8);
    g_meta.vault_wrap_normal_nonce_b64 = (const char*)sqlite3_column_text(st, 9);
    g_meta.vault_wrap_recovery_ct_b64  = (const char*)sqlite3_column_text(st, 10);
    g_meta.vault_wrap_recovery_nonce_b64 = (const char*)sqlite3_column_text(st, 11);

    sqlite3_finalize(st);
    Serial.println("[IO] loadMeta OK");
    return true;
  } else {
    sqlite3_finalize(st);
    Serial.println("[IO] loadMeta: no rows");
    return false;
  }
}

static bool saveMeta() {
  Serial.println("[IO] saveMeta (DB)");
  if (!db_open()) return false;

  if (!db_begin()) return false;

  if (!db_exec("DELETE FROM meta;")) { db_rollback(); return false; }

  const char* sql = "INSERT INTO meta(version, db_uuid, kdf_name, kdf_iters, "
                    "salt1, salt2, verifier_normal_b64, verifier_recovery_b64, "
                    "vault_wrap_normal_ct_b64, vault_wrap_normal_nonce_b64, "
                    "vault_wrap_recovery_ct_b64, vault_wrap_recovery_nonce_b64) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) { db_rollback(); return false; }

  sqlite3_bind_int(st, 1, (int)g_meta.version);
  sqlite3_bind_text(st, 2, g_meta.db_uuid.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 3, g_meta.kdf_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(st, 4, (int)g_meta.kdf_iters);
  sqlite3_bind_blob(st, 5, g_meta.kdf_salt1, 16, SQLITE_TRANSIENT);
  sqlite3_bind_blob(st, 6, g_meta.kdf_salt2, 16, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 7, g_meta.verifier_normal_b64.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 8, g_meta.verifier_recovery_b64.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 9, g_meta.vault_wrap_normal_ct_b64.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 10, g_meta.vault_wrap_normal_nonce_b64.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 11, g_meta.vault_wrap_recovery_ct_b64.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(st, 12, g_meta.vault_wrap_recovery_nonce_b64.c_str(), -1, SQLITE_TRANSIENT);

  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) { db_rollback(); return false; }

  if (!db_commit()) { db_rollback(); return false; }
  Serial.println("[IO] saveMeta OK");
  return true;
}

static bool loadItems() {
  Serial.println("[IO] loadItems (DB encrypted names/labels)");
  LoadingScope loading("LOADING", "Reading categories...");
  g_vault.categories.clear();

  if (!db_open()) return false;

  // ---- Load categories (with encrypted names from category_meta) ----
  {
    const char* sql =
      "SELECT c.id, c.name, "
      "COALESCE(cm.name_ct_b64,''), COALESCE(cm.name_nonce_b64,'') "
      "FROM categories c "
      "LEFT JOIN category_meta cm ON cm.category_id = c.id;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) return false;

    while (sqlite3_step(st) == SQLITE_ROW) {
      Category c;
      c.db_id = (int32_t)sqlite3_column_int(st, 0);

      const char* plain_c = (const char*)sqlite3_column_text(st, 1);
      const char* ct_c    = (const char*)sqlite3_column_text(st, 2);
      const char* nonce_c = (const char*)sqlite3_column_text(st, 3);

      String plain = plain_c ? String(plain_c) : String();
      String ct    = ct_c ? String(ct_c) : String();
      String nonce = nonce_c ? String(nonce_c) : String();

      String dec;
      bool decOk = false;
      if (ct.length() && nonce.length() && g_crypto.K_meta.size() == 32) {
        std::vector<uint8_t> aad;
        make_category_field_aad(g_meta.db_uuid, c.db_id, "name", aad);
        decOk = decrypt_string_meta_b64(aad, ct, nonce, dec);
      }

      c.name = decOk ? dec : plain;
      if (!c.name.length()) c.name = "<unnamed>";

      g_vault.categories.push_back(c);

      char buf[96];
      snprintf(buf, sizeof(buf), "Categories %u", (unsigned)g_vault.categories.size());
      updateLoading(buf);
      delay(1);
    }
    sqlite3_finalize(st);
  }

  // Sort categories by decrypted name (case-insensitive)
  std::sort(g_vault.categories.begin(), g_vault.categories.end(),
    [](const Category& a, const Category& b) {
      return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });

  updateLoading("Loading items...");

  // ---- Load items per category (with encrypted labels from item_meta) ----
  for (auto& c : g_vault.categories) {
    const char* sql =
      "SELECT i.id, i.label_plain, "
      "COALESCE(im.label_ct_b64,''), COALESCE(im.label_nonce_b64,''), "
      "i.pw_ct_b64, i.pw_nonce_b64 "
      "FROM items i "
      "LEFT JOIN item_meta im ON im.item_id = i.id "
      "WHERE i.category_id=?;";
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int(st, 1, c.db_id);

    while (sqlite3_step(st) == SQLITE_ROW) {
      PasswordItem it;

      const char* id_c = (const char*)sqlite3_column_text(st, 0);
      if (!id_c) continue;
      it.id = String(id_c);

      const char* plainLabel_c = (const char*)sqlite3_column_text(st, 1);
      const char* ct_c         = (const char*)sqlite3_column_text(st, 2);
      const char* nonce_c      = (const char*)sqlite3_column_text(st, 3);
      const char* pw_ct_c      = (const char*)sqlite3_column_text(st, 4);
      const char* pw_nonce_c   = (const char*)sqlite3_column_text(st, 5);

      String plainLabel = plainLabel_c ? String(plainLabel_c) : String();
      String ct         = ct_c ? String(ct_c) : String();
      String nonce      = nonce_c ? String(nonce_c) : String();

      // Decrypt label from item_meta; fallback to plaintext if needed
      String decLabel;
      bool decOk = false;
      if (ct.length() && nonce.length() && g_crypto.K_meta.size() == 32) {
        std::vector<uint8_t> aad;
        make_item_label_aad(g_meta.db_uuid, it.id, aad);
        decOk = decrypt_string_meta_b64(aad, ct, nonce, decLabel);
      }
      it.label_plain = decOk ? decLabel : plainLabel;
      if (!it.label_plain.length()) it.label_plain = "<unnamed>";

      it.pw_ct_b64 = pw_ct_c ? String(pw_ct_c) : String();
      it.pw_nonce_b64 = pw_nonce_c ? String(pw_nonce_c) : String();

      // History (unchanged)
      {
        const char* sqlh =
          "SELECT pw_ct_b64, pw_nonce_b64, ts FROM pw_history WHERE item_id=? ORDER BY id ASC;";
        sqlite3_stmt* sth = nullptr;
        if (sqlite3_prepare_v2(g_db, sqlh, -1, &sth, nullptr) != SQLITE_OK) { sqlite3_finalize(st); return false; }
        sqlite3_bind_text(sth, 1, it.id.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(sth) == SQLITE_ROW) {
          PasswordVersion pv;
          pv.pw_ct_b64 = (const char*)sqlite3_column_text(sth, 0);
          pv.pw_nonce_b64 = (const char*)sqlite3_column_text(sth, 1);
          pv.ts = (uint32_t)sqlite3_column_int(sth, 2);
          it.pw_history.push_back(pv);
        }
        sqlite3_finalize(sth);
      }

      c.items.push_back(it);
    }
    sqlite3_finalize(st);

    // Sort items by decrypted label (case-insensitive)
    std::sort(c.items.begin(), c.items.end(),
      [](const PasswordItem& a, const PasswordItem& b) {
        return strcasecmp(a.label_plain.c_str(), b.label_plain.c_str()) < 0;
      });
  }

  updateLoading("Preparing UI...");
  refreshDecryptedItemNames();

  Serial.printf("[IO] loadItems OK, categories=%u\n", (unsigned)g_vault.categories.size());
  return true;
}

static bool saveItems() {
  Serial.println("[IO] saveItems (DB no-op)");
  return true;
}

static uint8_t loadPaletteSetting() {
  if (!g_prefs.begin(UI_NS, true, MSC_PART)) return 0;
  uint8_t palette = (uint8_t)g_prefs.getUChar(UI_PALETTE_KEY, 0);
  g_prefs.end();
  if (palette >= UI_PaletteCount()) return 0;
  return palette;
}

static void savePaletteSetting(uint8_t palette) {
  uint8_t safePalette = (palette < UI_PaletteCount()) ? palette : 0;
  if (!g_prefs.begin(UI_NS, false, MSC_PART)) return;
  g_prefs.putUChar(UI_PALETTE_KEY, safePalette);
  g_prefs.end();
}

static uint8_t loadInvertMenuSetting() {
  if (!g_prefs.begin(UI_NS, true, MSC_PART)) return 1;
  uint8_t value = (uint8_t)g_prefs.getUChar(UI_INVERT_MENU_KEY, 1);
  g_prefs.end();
  return value ? 1 : 0;
}

static uint8_t loadInvertInputSetting() {
  if (!g_prefs.begin(UI_NS, true, MSC_PART)) return 0;
  uint8_t value = (uint8_t)g_prefs.getUChar(UI_INVERT_INPUT_KEY, 0);
  g_prefs.end();
  return value ? 1 : 0;
}

static void saveInputSettings() {
  if (!g_prefs.begin(UI_NS, false, MSC_PART)) return;
  g_prefs.putUChar(UI_INVERT_MENU_KEY, g_settings.invertMenu ? 1 : 0);
  g_prefs.putUChar(UI_INVERT_INPUT_KEY, g_settings.invertInput ? 1 : 0);
  g_prefs.end();
}

static void applyInputSettings() {
  menu.setInvertDirection(g_settings.invertMenu != 0);
  input.setInputInvert(g_settings.invertInput != 0);
}

static bool ensureConfigInputColumns() {
  bool ok = true;
  if (!db_config_has_column("invert_menu")) {
    if (!db_exec("ALTER TABLE config ADD COLUMN invert_menu INTEGER DEFAULT 1;")) ok = false;
  }
  if (!db_config_has_column("invert_input")) {
    if (!db_exec("ALTER TABLE config ADD COLUMN invert_input INTEGER DEFAULT 0;")) ok = false;
  }
  return ok && db_config_has_column("invert_menu") && db_config_has_column("invert_input");
}

static bool loadConfig() {
  Serial.println("[IO] loadConfig (DB + NVS)");
  g_settings.palette = loadPaletteSetting();
  g_settings.invertMenu = loadInvertMenuSetting();
  g_settings.invertInput = loadInvertInputSetting();
  UI_SetPalette(g_settings.palette);
  applyInputSettings();

  if (!db_open()) return false;
  const bool hasInputColumns = ensureConfigInputColumns();
  const char* sql = hasInputColumns
    ? "SELECT uppercase, lowercase, number, symbol, invert_menu, invert_input FROM config LIMIT 1;"
    : "SELECT uppercase, lowercase, number, symbol FROM config LIMIT 1;";
  sqlite3_stmt* st = nullptr;
  int rc = sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr);
  if (rc != SQLITE_OK) return false;

  if (sqlite3_step(st) == SQLITE_ROW) {
    g_settings.uppercase = (uint8_t)sqlite3_column_int(st, 0);
    g_settings.lowercase = (uint8_t)sqlite3_column_int(st, 1);
    g_settings.number    = (uint8_t)sqlite3_column_int(st, 2);
    g_settings.symbol    = (uint8_t)sqlite3_column_int(st, 3);
    if (hasInputColumns) {
      uint8_t dbInvertMenu = (uint8_t)(sqlite3_column_int(st, 4) ? 1 : 0);
      uint8_t dbInvertInput = (uint8_t)(sqlite3_column_int(st, 5) ? 1 : 0);
      if (dbInvertMenu != g_settings.invertMenu || dbInvertInput != g_settings.invertInput) {
        Serial.printf("[IO] loadConfig NVS input overrides DB IM=%u II=%u (DB IM=%u II=%u)\n", g_settings.invertMenu, g_settings.invertInput, dbInvertMenu, dbInvertInput);
      }
    }
    sqlite3_finalize(st);
    applyInputSettings();
    Serial.printf("[IO] loadConfig OK U=%u L=%u S=%u N=%u P=%u IM=%u II=%u\n", g_settings.uppercase, g_settings.lowercase, g_settings.symbol, g_settings.number, g_settings.palette, g_settings.invertMenu, g_settings.invertInput);
    return true;
  }
  sqlite3_finalize(st);

  return saveConfig();
}

static bool saveConfig() {
  Serial.println("[IO] saveConfig (DB + NVS)");
  saveInputSettings();
  applyInputSettings();
  if (!db_open()) return false;
  const bool hasInputColumns = ensureConfigInputColumns();
  if (!db_begin()) return false;
  if (!db_exec("DELETE FROM config;")) { db_rollback(); return false; }
  const char* sql = hasInputColumns
    ? "INSERT INTO config(uppercase, lowercase, number, symbol, invert_menu, invert_input) VALUES (?, ?, ?, ?, ?, ?);"
    : "INSERT INTO config(uppercase, lowercase, number, symbol) VALUES (?, ?, ?, ?);";
  sqlite3_stmt* st = nullptr;
  if (sqlite3_prepare_v2(g_db, sql, -1, &st, nullptr) != SQLITE_OK) { db_rollback(); return false; }
  sqlite3_bind_int(st, 1, (int)g_settings.uppercase);
  sqlite3_bind_int(st, 2, (int)g_settings.lowercase);
  sqlite3_bind_int(st, 3, (int)g_settings.number);
  sqlite3_bind_int(st, 4, (int)g_settings.symbol);
  if (hasInputColumns) {
    sqlite3_bind_int(st, 5, (int)(g_settings.invertMenu ? 1 : 0));
    sqlite3_bind_int(st, 6, (int)(g_settings.invertInput ? 1 : 0));
  }
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) { db_rollback(); return false; }
  if (!db_commit()) { db_rollback(); return false; }
  savePaletteSetting(g_settings.palette);
  saveInputSettings();
  UI_SetPalette(g_settings.palette);
  applyInputSettings();
  Serial.printf("[IO] saveConfig OK P=%u IM=%u II=%u\n", g_settings.palette, g_settings.invertMenu, g_settings.invertInput);
  return true;
}

