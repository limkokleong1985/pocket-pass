//20_ui.ino
// ==== UI-safe helpers ====
static void log_stack(const char* tag) {
#if defined(ARDUINO_ARCH_ESP32)
  UBaseType_t watermark = uxTaskGetStackHighWaterMark(nullptr);
  Serial.printf("[STACK] %s watermark=%u words (%u bytes)\n",tag, (unsigned)watermark, (unsigned)watermark * sizeof(StackType_t));
#else
  Serial.printf("[STACK] %s (not ESP32)\n", tag);
#endif
}

// Build a masked preview of length 'len' directly into 'out' buffer safely.
// out_size must be > 0; it will be NUL-terminated.
static void build_masked_preview(char* out, size_t out_size, size_t len) {
  if (!out || out_size == 0) return;
  size_t n = (len < (out_size - 1)) ? len : (out_size - 1);
  for (size_t i = 0; i < n; ++i) out[i] = '*';
  out[n] = '\0';
}

// ==== UI Callbacks for text input ====
static void TI_OnSave(const char* s) { g_ti_result = String(s); g_ti_done = true; }
static void TI_OnCancel() { g_ti_canceled = true; g_ti_done = true; }

// Welcome/Unlock helpers
static void WELCOME_OnSelect(uint8_t idx, const char* label) {
  if (label && String(label) == "[ NEXT TO PASSCODE ]") g_welcome_done = true;
}
static void WELCOME_OnBack() { /* ignore back on welcome screen */ }

static void UNLOCKFAILED_OnSelect(uint8_t idx, const char* /*label*/) {
  g_unlock_failed_choice = idx;
  g_unlock_failed_done = true;
}
static void UNLOCKFAILED_OnBack() {
  g_unlock_failed_choice = 2;
  g_unlock_failed_done = true;
}

static inline void setReturnState(MenuContext ctx, int idx, const String& key = "") {
  g_returnState.ctx = ctx;
  g_returnState.selectedIndex = idx;
  g_returnState.itemKey = key;
  g_returnState.valid = true;
}

static inline void clearReturnState() {
  g_returnState.valid = false;
}

static void showLoading(const char* title, const char* subtitle) {
  //LCD_BeginTransition();
  static char tbuf[64];
  static char sbuf[160];
  const char* t = title && title[0] ? title : "LOADING";
  strncpy(tbuf, t, sizeof(tbuf) - 1); tbuf[sizeof(tbuf) - 1] = 0;

  if (subtitle && subtitle[0]) { strncpy(sbuf, subtitle, sizeof(sbuf) - 1); sbuf[sizeof(sbuf) - 1] = 0; }
  else sbuf[0] = 0;

  menu.clearScreen(BLACK);
  menu.setTitle(tbuf);
  menu.setSubTitle(sbuf);
  const char* empty[1] = { nullptr };
  menu.setMenu(empty, 0);
  LCD_EndTransition();
  menuLoopAuto();
}

struct LoadingScope {
  LoadingScope(const char* title = "LOADING", const char* subtitle = nullptr) { showLoading(title, subtitle); }
  ~LoadingScope() { hideLoading(); }
};

static void updateLoading(const char* subtitle) {
  static char sbuf[160];
  if (!subtitle) subtitle = "";
  strncpy(sbuf, subtitle, sizeof(sbuf) - 1);
  sbuf[sizeof(sbuf) - 1] = 0;
  menu.setSubTitle(sbuf);
  menuLoopAuto();
}

static void hideLoading() {
  //LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menuLoopAuto();
}

// Return-state helpers
static bool getCurrentAccountKey(String& outKey, size_t& outCatIdx, size_t& outPwdIdx) {
  if (g_ctx_categoryIndex >= g_vault.categories.size()) return false;
  Category& cat = g_vault.categories[g_ctx_categoryIndex];
  size_t pwdIdx = g_ctx_passwordIndex;
  if (pwdIdx >= cat.items.size()) return false;
  outKey = cat.items[pwdIdx].id;
  outCatIdx = g_ctx_categoryIndex;
  outPwdIdx = pwdIdx;
  return true;
}

static bool selectDestinationCategory(size_t sourceCidx, size_t& outDestCidx) {
  if (g_vault.categories.size() <= 1) {
    waitForButtonB("Info", "No other categories", "OK");
    return false;
  }

  // Save current context to restore after modal
  MenuContext savedCtx = g_menuCtx;
  int savedSel = menu.getSelectedIndex();

  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Move To");
  menu.setSubTitle("Select category");

  static const char* items[64];
  static size_t mapIndex[64]; // map from visible index -> actual category index
  uint8_t count = 0;
  for (size_t i = 0; i < g_vault.categories.size() && count < 64; ++i) {
    if (i == sourceCidx) continue;
    items[count] = g_vault.categories[i].name.c_str();
    mapIndex[count] = i;
    count++;
  }
  items[count] = "[ CANCEL ]";
  mapIndex[count] = SIZE_MAX;
  count++;

  menu.setMenu(items, count);
  LCD_EndTransition();

  // Temporary modal: poll the buttons like other modals
  g_menuCtx = MenuContext::None; // indicate we're in a modal
  bool done = false;
  outDestCidx = SIZE_MAX;

  pinMode(BTN_SELECT, INPUT_PULLUP); // SELECT
  pinMode(BTN_BACK, INPUT_PULLUP); // BACK
  int lastB = digitalRead(BTN_SELECT);
  int lastA = digitalRead(BTN_BACK);

  while (!done) {
    menuLoopAuto();

    int b = digitalRead(BTN_SELECT);
    if (lastB == HIGH && b == LOW) {
      int idx = menu.getSelectedIndex();
      if (idx >= 0 && idx < (int)count) {
        if (mapIndex[idx] != SIZE_MAX) {
          outDestCidx = mapIndex[idx];
          done = true;
        } else {
          done = true; // cancel
        }
      }
    }
    lastB = b;

    int a = digitalRead(BTN_BACK);
    if (lastA == HIGH && a == LOW) {
      done = true; // treat back as cancel
    }
    lastA = a;

    delay(5);
  }

  LCD_BeginTransition();

  // Restore handlers and context
  g_menuCtx = savedCtx;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
  menu.setSelectedIndex(savedSel);
  menu.redrawHeader();

  return outDestCidx != SIZE_MAX;
}


enum class PwGenMode : uint8_t { Auto = 0, Manual, Cancel };

static volatile bool g_pw_mode_done = false;
static volatile uint8_t g_pw_mode_choice = 2;

static void PW_MODE_OnSelect(uint8_t idx, const char* /*label*/) {
  g_pw_mode_choice = idx;
  g_pw_mode_done = true;
}
static void PW_MODE_OnBack() {
  g_pw_mode_choice = 2; // CANCEL
  g_pw_mode_done = true;
}

static PwGenMode promptPwGenMode(const char* title = "Password Mode") {
  // Build modal screen
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle(title);
  menu.setSubTitle("Choose method");
  static const char* items[] = { "[ AUTO GENERATE ]", "[ MANUAL DEFINE ]", "[ CANCEL ]" };
  menu.setMenu(items, 3);
  menu.setSelectedIndex(0);
  LCD_EndTransition();

  // Save state to restore after modal
  MenuContext savedCtx = g_menuCtx;
  int savedSel = menu.getSelectedIndex();

  // Isolate modal
  g_menuCtx = MenuContext::None;
  menu.setOnSelect(nullptr);
  menu.setOnBack(nullptr);

  // Modal handlers
  g_pw_mode_done = false;
  g_pw_mode_choice = 2; // default: CANCEL
  menu.setOnSelect(PW_MODE_OnSelect);
  menu.setOnBack(PW_MODE_OnBack);

  pinMode(BTN_SELECT, INPUT_PULLUP);
  int lastB = digitalRead(BTN_SELECT);

  while (!g_pw_mode_done) {
    menuLoopAuto();
    int b = digitalRead(BTN_SELECT);
    if (lastB == HIGH && b == LOW) {
      // Treat physical press as "select current"
      int sel = menu.getSelectedIndex();
      g_pw_mode_choice = (sel >= 0 && sel < 3) ? sel : 2;
      g_pw_mode_done = true;
    }
    lastB = b;
    delay(5);
  }

  //LCD_BeginTransition();

  // Restore main handlers based on saved context
  switch (savedCtx) {
    case MenuContext::MainMenu:
    case MenuContext::CategoryScreen_Main:
    case MenuContext::CategoryScreen_PwdSub:
    case MenuContext::Settings:
    case MenuContext::Settings_Password:
      menu.setOnSelect(MENU_OnSelect);
      menu.setOnBack(MENU_OnBack);
      break;
    default:
      menu.setOnSelect(nullptr);
      menu.setOnBack(nullptr);
      break;
  }

  // Restore selection and header (prevents “stuck” feel)
  menu.setSelectedIndex(savedSel);
  menu.redrawHeader();

  // Restore context last
  g_menuCtx = savedCtx;

  if (g_pw_mode_choice == 0) return PwGenMode::Auto;
  if (g_pw_mode_choice == 1) return PwGenMode::Manual;
  return PwGenMode::Cancel;
}

// OK modal state + callbacks
static volatile bool g_ok_modal_done = false;

static void OKMODAL_OnSelect(uint8_t /*idx*/, const char* /*label*/) {
  Serial.println("[UI] OKMODAL_OnSelect");
  g_ok_modal_done = true;
}
static void OKMODAL_OnBack() {
  Serial.println("[UI] OKMODAL_OnBack");
  g_ok_modal_done = true;
}

static void waitForButtonB(const char* title, const char* message, const char* btn) {
  Serial.printf("[UI] waitForButtonB: %s | %s | btn=%s\n", title ? title : "", message ? message : "", btn ? btn : "OK");

  // Save current UI state to fully restore after modal
  MenuContext savedCtx = g_menuCtx;
  int savedSel = menu.getSelectedIndex();

  // Enter modal: isolate context and handlers
  g_menuCtx = MenuContext::None;
  menu.setOnSelect(nullptr);
  menu.setOnBack(nullptr);

  static char tbuf[64];
  static char sbuf[200];
  static const char* items[1];

  pinMode(BTN_BACK, INPUT_PULLUP);
  pinMode(BTN_SELECT, INPUT_PULLUP);

  // Build modal content
  const char* tt = title && title[0] ? title : "";
  strncpy(tbuf, tt, sizeof(tbuf)-1); tbuf[sizeof(tbuf)-1] = 0;

  const char* mm = message ? message : "";
  strncpy(sbuf, mm, sizeof(sbuf)-1); sbuf[sizeof(sbuf)-1] = 0;

  items[0] = (btn && btn[0]) ? btn : "OK";

  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle(tbuf);
  menu.setSubTitle(sbuf);
  menu.setMenu(items, 1);
  menu.setSelectedIndex(0);
  LCD_EndTransition();

  // Use dedicated modal handlers and also watch physical button
  g_ok_modal_done = false;
  menu.setOnSelect(OKMODAL_OnSelect);
  menu.setOnBack(OKMODAL_OnBack);

  int lastB = digitalRead(BTN_SELECT);
  while (!g_ok_modal_done) {
    menuLoopAuto();
    int b = digitalRead(BTN_SELECT);
    if (lastB == HIGH && b == LOW) {
      // Physical select press as a fallback
      g_ok_modal_done = true;
    }
    lastB = b;
    delay(5);
  }

  //LCD_BeginTransition();

  // Restore the screen and handlers based on saved context
  switch (savedCtx) {
    case MenuContext::MainMenu:
    case MenuContext::CategoryScreen_Main:
    case MenuContext::CategoryScreen_PwdSub:
    case MenuContext::Settings:
    case MenuContext::Settings_Password:
      menu.setOnSelect(MENU_OnSelect);
      menu.setOnBack(MENU_OnBack);
      break;
    default:
      menu.setOnSelect(nullptr);
      menu.setOnBack(nullptr);
      break;
  }

  // Restore visual selection and header/title to prevent “stuck” feel
  menu.setSelectedIndex(savedSel);
  menu.redrawHeader();

  // Restore context last
  g_menuCtx = savedCtx;
}

// Archive viewer state for a single PasswordItem
static void restoreFromReturnState();
static void showArchivesForItem(Category& cat, size_t pwdIdx) {
  PasswordItem& it = cat.items[pwdIdx];
  const auto& hist = it.pw_history;
  if (hist.empty()) {
    waitForButtonB("Info", "No archived passwords", "OK");
    restoreFromReturnState();
    return;
  }

  // Order archives newest -> oldest (index 0 = newest)
  std::vector<size_t> order;
  order.reserve(hist.size());
  for (size_t i = 0; i < hist.size(); ++i) order.push_back(hist.size() - 1 - i);

  size_t pos = 0;

  // Helper to rebuild the archive screen
  auto rebuildArchiveMenu = [&](size_t posIdx) {
    menu.clearScreen(BLACK);

    // Title: "<name> (arch X/Y)"
    static char tbuf[64];
    const String& name = cat.item_names_decrypted[pwdIdx];
    snprintf(tbuf, sizeof(tbuf), "%s (arch %u/%u)",name.c_str(), (unsigned)(posIdx + 1), (unsigned)hist.size());
    menu.setTitle(tbuf);

    // Subtitle: masked preview of archived password
    String masked = "<decrypt err>";
    {
      String tmp;
      if (decrypt_password_history_version(it, hist[order[posIdx]], tmp)) {
        if (tmp.length() <= 4) masked = tmp;
        else {
          masked = tmp.substring(0, 4);
          for (size_t i = 4; i < tmp.length(); ++i) masked += '*';
        }
        for (size_t i = 0; i < tmp.length(); ++i) tmp.setCharAt(i, 0);
        tmp = "";
      }
    }

    static char sbuf[160];
    size_t n = min(sizeof(sbuf) - 1, (size_t)masked.length());
    memcpy(sbuf, masked.c_str(), n);
    sbuf[n] = 0;
    menu.setSubTitle(sbuf);

    // Build menu: SEND, SHOW, (NEXT), (PREV), BACK
    static const char* items[5];
    uint8_t count = 0;
    items[count++] = "[ SEND PASSWORD ]";
    items[count++] = "[ SHOW PASSWORD ]";
    bool hasNext = (posIdx + 1 < hist.size()); // older exists
    bool hasPrev = (posIdx > 0);               // newer exists
    if (hasNext) items[count++] = "[ NEXT ]";
    if (hasPrev) items[count++] = "[ PREV ]";
    items[count++] = "[ BACK ]";
  
    menu.setMenu(items, count);
    if (menu.getSelectedIndex() >= (int)count) menu.setSelectedIndex(0);
  };

  // Save current context/selection to restore
  MenuContext savedCtx = g_menuCtx;
  int savedSel = menu.getSelectedIndex();

  // Enter local archive loop
  g_menuCtx = MenuContext::CategoryScreen_PwdSub;
  bool exitArchive = false;

  // Utility to read current highlighted label from the items we just set
  auto currentLabel = [&]() -> String {
    static const char* items[5];
    uint8_t count = 0;
    items[count++] = "[ SEND PASSWORD ]";
    items[count++] = "[ SHOW PASSWORD ]";
    bool hasNext = (pos + 1 < order.size());
    bool hasPrev = (pos > 0);
    if (hasNext) items[count++] = "[ NEXT ]";
    if (hasPrev) items[count++] = "[ PREV ]";
    items[count++] = "[ BACK ]";

    int idx = menu.getSelectedIndex();
    if (idx < 0 || idx >= (int)count) return String();
    return String(items[idx]);
  };

  auto renderArchiveMenu = [&](size_t posIdx) {
    LCD_BeginTransition();
    rebuildArchiveMenu(posIdx);
    LCD_EndTransition();
  };

  pinMode(BTN_SELECT, INPUT_PULLUP);
  pinMode(BTN_BACK, INPUT_PULLUP);

  renderArchiveMenu(pos);

  // Simple polling loop for Select/Back
  int lastB = digitalRead(BTN_SELECT);
  int lastA = digitalRead(BTN_BACK);
  while (!exitArchive) {
    menuLoopAuto();

    int b = digitalRead(BTN_SELECT);
    if (lastB == HIGH && b == LOW) {
      String L = currentLabel();
      if (L == "[ SEND PASSWORD ]") {
        String pw;
        if (decrypt_password_history_version(it, hist[order[pos]], pw)) {
          hidKeyboardTypeString(pw);
          for (size_t i = 0; i < pw.length(); ++i) pw.setCharAt(i, 0);
          pw = "";
        } else {
          waitForButtonB("Error", "Decrypt failed", "OK");
        }
      } else if (L == "[ SHOW PASSWORD ]") {
        String pw;
        if (decrypt_password_history_version(it, hist[order[pos]], pw)) {
          waitForButtonB("Archived", pw.c_str(), "OK");
          for (size_t i = 0; i < pw.length(); ++i) pw.setCharAt(i, 0);
          pw = "";
        } else {
          waitForButtonB("Error", "Decrypt failed", "OK");
        }
      } else if (L == "[ NEXT ]") {
        if (pos + 1 < order.size()) pos++;
      } else if (L == "[ PREV ]") {
        if (pos > 0) pos--;
      } else if (L == "[ BACK ]") {
        exitArchive = true;
      }
      if (!exitArchive) renderArchiveMenu(pos);
    }
    lastB = b;

    int a = digitalRead(BTN_BACK);
    if (lastA == HIGH && a == LOW) {
      exitArchive = true;
    }
    lastA = a;

    delay(5);
  }

  // Restore menu context and selection
  g_menuCtx = savedCtx;
  menu.setSelectedIndex(savedSel);
  menu.redrawHeader();

  restoreFromReturnState();
}

static bool g_uiNeedsRender = true;
static UiState g_uiRenderedState = UiState::Locked;
static MenuContext g_uiRenderedMenuCtx = MenuContext::None;
static size_t g_uiRenderedCategory = SIZE_MAX;
static size_t g_uiRenderedPassword = SIZE_MAX;

static void uiInvalidate() {
  g_uiNeedsRender = true;
}

static void uiMarkRendered() {
  g_uiNeedsRender = false;
  g_uiRenderedState = g_state;
  g_uiRenderedMenuCtx = g_menuCtx;
  g_uiRenderedCategory = g_activeCategory;
  g_uiRenderedPassword = g_activePassword;
}

static bool uiRenderStateChanged() {
  return g_uiNeedsRender ||
         g_uiRenderedState != g_state ||
         g_uiRenderedMenuCtx != g_menuCtx ||
         g_uiRenderedCategory != g_activeCategory ||
         g_uiRenderedPassword != g_activePassword;
}

static void buildCategoryMainScreenUI(size_t cidx);
static void buildCategoryPasswordScreenUI(size_t cidx, size_t pidx);
static void uiRenderActiveScreen();

static void uiGoToMainMenu() {
  g_state = UiState::MainMenu;
  g_activePassword = SIZE_MAX;
  uiInvalidate();
}

static void uiGoToCategory(size_t cidx) {
  g_activeCategory = cidx;
  g_activePassword = SIZE_MAX;
  g_state = UiState::CategoryScreen;
  uiInvalidate();
}

static void uiOpenPasswordDetails(size_t cidx, size_t pidx) {
  g_activeCategory = cidx;
  g_activePassword = pidx;
  g_state = UiState::CategoryScreen;
  uiInvalidate();
}

static void uiGoToSettings() {
  g_state = UiState::Settings;
  uiInvalidate();
}

static void uiGoToSettingsPassword() {
  g_state = UiState::Settings_Password;
  uiInvalidate();
}

static void uiGoToSettingsPalette() {
  g_state = UiState::Settings_Palette;
  uiInvalidate();
}

static void uiGoToSettingsInput() {
  g_state = UiState::Settings_Input;
  uiInvalidate();
}

static void rebuildSettingsScreen() {
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
  g_menuCtx = MenuContext::Settings;
  menu.setSelectedIndex(0);
  uiGoToSettings();
  uiRenderActiveScreen();
}

static void restoreFromReturnState() {
  if (!g_returnState.valid) return;
  Serial.printf("[UI] restoreFromReturnState ctx=%d sel=%d key=%s\n",
                (int)g_returnState.ctx, g_returnState.selectedIndex, g_returnState.itemKey.c_str());

  switch (g_returnState.ctx) {
    case MenuContext::CategoryScreen_PwdSub: {
      size_t reIdx = SIZE_MAX;
      if (g_ctx_categoryIndex < g_vault.categories.size()) {
        Category& cat = g_vault.categories[g_ctx_categoryIndex];
        if (g_returnState.itemKey.length()) {
          for (size_t i = 0; i < cat.items.size(); ++i) {
            if (cat.items[i].id == g_returnState.itemKey) { reIdx = i; break; }
          }
        }
      }
      if (reIdx != SIZE_MAX) uiOpenPasswordDetails(g_ctx_categoryIndex, reIdx);
      else uiGoToCategory(g_ctx_categoryIndex);
      break;
    }

    case MenuContext::CategoryScreen_Main:
      uiGoToCategory(g_activeCategory);
      break;

    case MenuContext::Settings:
      uiGoToSettings();
      break;

    case MenuContext::Settings_Password:
      uiGoToSettingsPassword();
      break;

    case MenuContext::Settings_Palette:
      uiGoToSettingsPalette();
      break;

    case MenuContext::Settings_Input:
      uiGoToSettingsInput();
      break;

    default:
      break;
  }
  clearReturnState();
  uiInvalidate();
  uiRenderActiveScreen();
}

TextInputUI input("","", 3, TextInputUI::InputMode::STANDARD);
static constexpr unsigned long PASSCODE_SCREENSAVER_IDLE_MS = 30000UL;
static void runPasscodeScreensaver();

static String runTextInput(const char* title,
                    const char* description,
                    uint8_t maxLen,
                    TextInputUI::InputMode mode,
                    bool /*mask*/) {
  Serial.printf("[UI] runTextInput: %s | %s | maxLen=%u\n", title, description, maxLen);

  // TextInputUI::begin() already owns the screen transition.
  // Starting another one here causes a double animation on entry.

  // Configure the existing input instance
  input.setTitle(title ? title : "");
  input.setDescription(description ? description : "");
  input.setMaxLen(maxLen);
  input.setInputMode(mode);

  // Reset state and hooks
  g_ti_done = false;
  g_ti_canceled = false;
  g_ti_result = "";
  input.setOnSave(TI_OnSave);
  input.setOnCancel(TI_OnCancel);

  // Begin with the shared encoder (you already called input.begin(g_rotary) in setup)
  input.begin(g_rotary);
  unsigned long lastInteractionMs = millis();

  // Run until saved/canceled
  while (!g_ti_done) {
    input.update();
    if (input.consumeInteraction()) lastInteractionMs = millis();

    if (mode == TextInputUI::InputMode::PASSCODE && (millis() - lastInteractionMs) >= PASSCODE_SCREENSAVER_IDLE_MS) {
      runPasscodeScreensaver();
      input.begin(g_rotary);
      lastInteractionMs = millis();
    }

    serviceAutoLogout();
    delay(1); // be nice to the watchdog
  }


  if (g_ti_canceled) {
    Serial.println("[UI] runTextInput: canceled");
    
    return String();
  }
  input.setTitle("");
  input.setDescription("");
  input.setMaxLen(6);
  input.setInputMode(TextInputUI::InputMode::STANDARD);
  
  Serial.printf("[UI] runTextInput: saved (%u chars)\n", (unsigned)g_ti_result.length());
  return g_ti_result;
}

static String promptPasscode6(const char* title, const char* desc) {
  Serial.printf("[UI] promptPasscode6: %s | %s\n", title, desc);
  return runTextInput(title, desc, 6, TextInputUI::InputMode::PASSCODE, true);
}

static String promptExact(const char* title, const char* desc, const char* expect, uint8_t maxLen) {
  Serial.printf("[UI] promptExact: %s | %s | expect=%s\n", title, desc, expect);
  String s = runTextInput(title, desc, maxLen, TextInputUI::InputMode::STANDARD, false);
  s.trim();
  return (s == expect) ? s : String();
}

static void hidKeyboardTypeString(const String& s) {
  
  for (size_t i = 0; i < s.length(); ++i) {
    KeyboardHID.write((uint8_t)s[i]);
    delay(10);
  }
  delay(5);
}

static void hidKeyboardTypeBytes(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    KeyboardHID.write(p[i]);
    delay(10);
  }
  delay(5);
}

static bool passcodeScreensaverWakeRequested() {
  g_rotary.update();
  return g_rotary.wasTurnedCW() || g_rotary.wasTurnedCCW() ||
         g_rotary.wasPressedA() || g_rotary.wasPressedB() ||
         g_rotary.wasReleasedA();
}

static void drawPasscodeScreensaverFrame(uint8_t palette, unsigned long tick) {
  const uint16_t bg = UI_ColorBg();
  const uint16_t fg = UI_ColorFg();
  const uint16_t accent = UI_ColorAccent();
  const uint16_t selBg = UI_ColorSelectedBg();
  const char* paletteName = UI_PaletteName(palette);

  LCD_BeginFrame();
  LCD_Clear(bg);

  if (strcmp(paletteName, "MATRIX") == 0) {
    static const char glyphs[] = "0123456789ABCDEF#%+*?@";
    static const uint8_t glyphCount = sizeof(glyphs) - 1;
    const uint16_t colStep = 9;
    const uint16_t rowStep = 10;

    for (uint16_t x = 6; x < LCD_Width(); x += colStep) {
      const uint16_t columnSeed = (uint16_t)(x * 10U);
      const uint16_t trailLen = (uint16_t)(10 + ((x / colStep) % 6));
      const uint16_t speed = (uint16_t)(2 + ((x / colStep) % 3));
      const uint16_t head = (uint16_t)(((tick / speed) + columnSeed) % (LCD_Height() + trailLen * rowStep + 40));

      for (uint8_t i = 0; i < trailLen; ++i) {
        int16_t y = (int16_t)head - (int16_t)(i * rowStep);
        if (y < -12 || y > (int16_t)LCD_Height() - 12) continue;

        uint16_t glyphIdx = (uint16_t)((tick / 2 + columnSeed + i * 7U) % glyphCount);
        char c[2] = { glyphs[glyphIdx], 0 };

        uint16_t color = accent;
        if (i == 0) color = selBg;
        else if (i <= 8) color = fg;

        drawString(x, (uint16_t)y, c, color, bg, 1, false);
      }
    }

    //drawString(18, (uint16_t)(LCD_Height() - 28), "", accent, bg, 1, false);

  } else if (strcmp(paletteName, "PIPBOY") == 0) {
    drawString(18, 36, "PIP-OS 3000", fg, bg, 2, false);
    drawString(18, 62, "VAULT ACCESS LOCKED", accent, bg, 1, false);

    const uint16_t graphX = 16;
    const uint16_t graphY = 104;
    const uint16_t graphW = 138;
    const uint16_t graphH = 72;
    LCD_DrawRect(graphX, graphY, graphW, graphH, fg);
    for (uint16_t x = graphX + 4; x < graphX + graphW - 4; x += 10) LCD_DrawLine(x, graphY + 1, x, graphY + graphH - 2, accent);
    for (uint16_t y = graphY + 10; y < graphY + graphH - 2; y += 10) LCD_DrawLine(graphX + 1, y, graphX + graphW - 2, y, accent);

    uint16_t prevX = graphX + 4;
    uint16_t prevY = graphY + graphH / 2;
    for (uint16_t x = 0; x < graphW - 10; x += 6) {
      uint16_t px = graphX + 4 + x;
      uint16_t wave = (uint16_t)((tick / 3 + x * 5U) % 48U);
      uint16_t py = (uint16_t)(graphY + 10 + (wave < 24 ? wave : 48 - wave));
      LCD_DrawLine(prevX, prevY, px, py, selBg);
      prevX = px;
      prevY = py;
    }

    char statA[24];
    char statB[24];
    snprintf(statA, sizeof(statA), "SIG %02u%%", (unsigned)((tick / 5) % 100));
    snprintf(statB, sizeof(statB), "RAD %02u", (unsigned)((tick / 7) % 40));
    drawString(18, 196, statA, fg, bg, 2, false);
    drawString(18, 224, statB, fg, bg, 2, false);
    drawString(18, 262, "TAP ANY KEY TO WAKE", accent, bg, 1, false);

  } else if (strcmp(paletteName, "TERMINAL") == 0) {
    drawString(18, 70, "POCKET PASS", fg, bg, 2, false);
    drawString(18, 110, "SYSTEM LOCKED", fg, bg, 2, false);
    drawString(18, 150, "> ENTER PASSCODE_", (tick / 20) % 2 ? fg : accent, bg, 2, false);
    for (uint16_t y = 200; y < 280; y += 16) {
      char line[20];
      snprintf(line, sizeof(line), "CHK %02u  OK", (unsigned)((tick / 7 + y) % 100));
      drawString(18, y, line, accent, bg, 1, false);
    }

  } else if (strcmp(paletteName, "MONO") == 0) {
    uint16_t box = 28;
    uint16_t x = (uint16_t)((tick / 2) % (LCD_Width() - box));
    uint16_t y = (uint16_t)((tick / 3) % (LCD_Height() - box));
    LCD_DrawRect(x, y, box, box, fg);
    drawString(26, 145, "LOCKED", fg, bg, 3, false);

  } else if (strcmp(paletteName, "ICE") == 0) {
    for (uint16_t y = 20; y < LCD_Height(); y += 26) {
      uint16_t w = (uint16_t)(30 + ((tick + y * 7U) % 90));
      LCD_FillRect(10, y, w, 4, accent);
    }
    drawString(24, 140, "ICE LOCK", fg, bg, 3, false);

  } else if (strcmp(paletteName, "AMBER") == 0) {
    drawString(24, 70, "AMBER CRT", fg, bg, 3, false);
    for (uint16_t y = 120; y < 250; y += 18) {
      char hexline[18];
      snprintf(hexline, sizeof(hexline), "%04X %04X", (unsigned)((tick + y) & 0xFFFF), (unsigned)((tick * 3 + y * 9) & 0xFFFF));
      drawString(32, y, hexline, accent, bg, 2, false);
    }

  } else if (strcmp(paletteName, "DRACULA") == 0) {
    drawString(28, 42, "DRACULA NODE", fg, bg, 2, false);
    for (uint16_t y = 86; y < 246; y += 24) {
      uint16_t bite = (uint16_t)(18 + ((tick / 6 + y) % 80));
      LCD_DrawLine(30, y, (uint16_t)(30 + bite), y, accent);
      LCD_DrawLine((uint16_t)(30 + bite), y, (uint16_t)(38 + bite), (uint16_t)(y + 8), selBg);
      LCD_DrawLine((uint16_t)(38 + bite), (uint16_t)(y + 8), (uint16_t)(46 + bite), y, selBg);
    }
    drawString(34, 274, "NIGHT MODE LOCKED", selBg, bg, 1, false);

  } else if (strcmp(paletteName, "SOLARIZED") == 0) {
    drawString(20, 38, "SOLAR GRID", fg, bg, 2, false);
    const uint16_t sunX = 126;
    const uint16_t sunY = 102;
    const uint16_t sunR = (uint16_t)(18 + ((tick / 10) % 8));
    LCD_FillCircle(sunX, sunY, 18, accent);
    LCD_DrawCircle(sunX, sunY, sunR, selBg);
    for (uint16_t y = 150; y < 270; y += 16) {
      uint16_t width = (uint16_t)(24 + ((tick / 5 + y) % 90));
      LCD_DrawLine(18, y, (uint16_t)(18 + width), y, fg);
    }
    drawString(24, 286, "CHARGE HOLD", accent, bg, 1, false);

  } else if (strcmp(paletteName, "OCEAN") == 0) {
    drawString(32, 34, "OCEAN DEPTH", fg, bg, 2, false);
    const uint16_t waveTop = 72;
    const uint16_t waveBottom = 250;
    for (uint16_t y = waveTop; y < waveBottom; y += 18) {
      uint16_t wave = (uint16_t)((tick / 3 + y * 5U) % 30U);
      for (uint16_t x = 12; x < LCD_Width() - 12; x += 12) {
        uint16_t crest = (uint16_t)(y + ((x / 12 + wave) % 2 ? 3 : 0));
        LCD_DrawLine(x, crest, (uint16_t)(x + 8), crest, accent);
      }
    }
    for (uint16_t i = 0; i < 7; ++i) {
      uint16_t spawnX = (uint16_t)(18 + ((i * 19U + (tick / 9)) % 124U));
      uint16_t cycle = (uint16_t)((tick / (2U + (i % 3U))) % (waveBottom - waveTop + 40U));
      int16_t by = (int16_t)waveBottom - (int16_t)cycle;
      if (by < (int16_t)waveTop) by = (int16_t)(waveBottom - ((waveTop - by) / 2));
      uint16_t bx = (uint16_t)(spawnX + ((tick / 7 + i * 11U) % 5U));
      uint16_t r = (uint16_t)(2 + (i % 3U));
      LCD_DrawCircle(bx, (uint16_t)by, r, selBg);
      if ((i % 2U) == 0 && by + 8 < (int16_t)waveBottom) {
        LCD_DrawCircle((uint16_t)(bx + 3), (uint16_t)(by + 8), 1, fg);
      }
    }
    drawString(44, 284, "SEALED", fg, bg, 2, false);

  } else if (strcmp(paletteName, "CYBER") == 0) {
    drawString(22, 34, "CYBER LINK", fg, bg, 2, false);
    for (uint16_t y = 74; y < 240; y += 28) {
      for (uint16_t x = 18; x < 150; x += 24) {
        uint16_t pulse = (uint16_t)((tick / 4 + x + y) % 14U);
        LCD_DrawRect((uint16_t)(x + pulse / 3), y, 14, 14, accent);
        if (((tick / 8) + x + y) % 3 == 0) LCD_FillRect((uint16_t)(x + 4), (uint16_t)(y + 4), 6, 6, selBg);
      }
    }
    drawString(26, 274, "NEURAL PORT LOCK", selBg, bg, 1, false);

  } else if (strcmp(paletteName, "RED_ALERT") == 0) {
    bool flash = ((tick / 10) % 2) == 0;
    LCD_DrawRect(10, 30, LCD_Width() - 20, LCD_Height() - 60, flash ? fg : accent);
    LCD_DrawRect(14, 34, LCD_Width() - 28, LCD_Height() - 68, flash ? accent : fg);
    drawString(24, 110, "RED ALERT", flash ? selBg : fg, bg, 3, false);
    drawString(34, 156, "VAULT LOCKDOWN", accent, bg, 2, false);
    drawString(42, 214, "AUTH REQUIRED", fg, bg, 2, false);

  } else if (strcmp(paletteName, "PAPER") == 0) {
    drawString(30, 34, "ARCHIVE NOTE", fg, bg, 2, false);
    for (uint16_t y = 84; y < 258; y += 18) {
      uint16_t len = (uint16_t)(90 + ((tick / 9 + y * 3U) % 36U));
      LCD_DrawLine(20, y, (uint16_t)(20 + len), y, accent);
    }
    LCD_DrawLine(34, 76, 34, 260, selBg);
    drawString(32, 280, "vault locked", fg, bg, 2, false);

  } else if (strcmp(paletteName, "SEPIA") == 0) {
    drawString(24, 34, "SEPIA LOG", fg, bg, 2, false);
    for (uint16_t i = 0; i < 8; ++i) {
      uint16_t x = (uint16_t)(20 + i * 16);
      uint16_t h = (uint16_t)(40 + ((tick / 5 + i * 11U) % 90U));
      LCD_FillRect(x, (uint16_t)(220 - h), 10, h, accent);
    }
    drawString(24, 250, "RECORD SEALED", selBg, bg, 2, false);

  } else if (strcmp(paletteName, "SAGE") == 0) {
    drawString(30, 34, "SAGE FIELD", fg, bg, 2, false);
    for (uint16_t y = 214; y < 252; y += 10) {
      LCD_DrawLine(10, y, LCD_Width() - 12, y, accent);
    }
    for (uint16_t i = 0; i < 9; ++i) {
      uint16_t baseX = (uint16_t)(14 + i * 16);
      int16_t sway = (int16_t)((tick / 6 + i * 9U) % 14U) - 7;
      uint16_t tipX = (uint16_t)((int16_t)baseX + sway);
      uint16_t tipY = (uint16_t)(156 + (i % 3U) * 8U);
      LCD_DrawLine(baseX, 238, tipX, tipY, accent);
      LCD_DrawLine(tipX, (uint16_t)(tipY + 24), (uint16_t)(tipX + 8), (uint16_t)(tipY + 14), selBg);
      LCD_DrawLine(tipX, (uint16_t)(tipY + 10), (uint16_t)(tipX - 8), tipY, selBg);
      if ((i % 3U) != 1U) {
        LCD_DrawLine((uint16_t)(tipX + 1), (uint16_t)(tipY - 6), (uint16_t)(tipX + 5), (uint16_t)(tipY - 12), fg);
        LCD_DrawLine((uint16_t)(tipX + 5), (uint16_t)(tipY - 12), (uint16_t)(tipX + 9), (uint16_t)(tipY - 6), fg);
        LCD_DrawLine((uint16_t)(tipX + 9), (uint16_t)(tipY - 6), (uint16_t)(tipX + 5), tipY, fg);
        LCD_DrawLine((uint16_t)(tipX + 5), tipY, (uint16_t)(tipX + 1), (uint16_t)(tipY - 6), fg);
        LCD_FillCircle((uint16_t)(tipX + 5), (uint16_t)(tipY - 6), 1, accent);
      }
    }
    for (uint16_t i = 0; i < 5; ++i) {
      uint16_t seedX = (uint16_t)(18 + ((tick / 5 + i * 27U) % 118U));
      uint16_t seedY = (uint16_t)(110 + ((tick / 7 + i * 19U) % 48U));
      LCD_DrawPixel(seedX, seedY, fg);
      LCD_DrawPixel((uint16_t)(seedX + 2), (uint16_t)(seedY + 1), selBg);
    }
    drawString(32, 276, "QUIET LOCK", fg, bg, 2, false);

  } else if (strcmp(paletteName, "LILAC") == 0) {
    drawString(34, 34, "LILAC DREAM", fg, bg, 2, false);
    for (uint16_t i = 0; i < 6; ++i) {
      uint16_t cx = (uint16_t)(30 + i * 20);
      uint16_t cy = (uint16_t)(120 + ((tick / 8 + i * 9U) % 36U));
      LCD_DrawCircle(cx, cy, 10, accent);
      LCD_DrawCircle((uint16_t)(cx + 8), cy, 10, accent);
      LCD_DrawCircle((uint16_t)(cx + 4), (uint16_t)(cy - 8), 10, selBg);
      LCD_FillCircle((uint16_t)(cx + 4), (uint16_t)(cy + 6), 3, fg);
    }
    drawString(44, 278, "SLEEP LOCK", selBg, bg, 2, false);

  } else {
    uint16_t radius = (uint16_t)(18 + ((tick / 4) % 24));
    LCD_DrawCircle(LCD_Width() / 2, LCD_Height() / 2, radius, fg);
    LCD_DrawCircle(LCD_Width() / 2, LCD_Height() / 2, radius + 12, accent);
    drawString(28, 142, UI_PaletteName(palette), selBg, bg, 2, false);
    drawString(40, 172, "LOCKED", fg, bg, 2, false);
  }

  LCD_EndFrame();
}

static void runPasscodeScreensaver() {
  const uint8_t palette = UI_GetPalette();
  while (true) {
    if (passcodeScreensaverWakeRequested()) break;
    drawPasscodeScreensaverFrame(palette, millis() / 4UL);
    delay(40);
  }
}

// ==== Menu Bridges ====
static void MENU_OnSelect(uint8_t idx, const char* label) {
  String L(label ? label : "");
  Serial.printf("[MENU] Select idx=%u label='%s' ctx=%d\n", idx, L.c_str(), (int)g_menuCtx);

  switch (g_menuCtx) {
    case MenuContext::MainMenu: {
      if (idx < g_vault.categories.size()) {
        uiGoToCategory(idx);
      } else {
        if (L == "[ ADD CATEGORY ]") {
          addCategory();
        } else if (L == "[ MAX CATEGORIES REACHED ]") {
          waitForButtonB("Limit Reached", "Max categories is 60", "OK");
        } else if (L == "[ SETTING ]") {
          uiGoToSettings();
        }
      }
    } break;

    case MenuContext::CategoryScreen_Main: {
      if (g_ctx_categoryIndex >= g_vault.categories.size()) { uiGoToMainMenu(); break; }
      Category& cat = g_vault.categories[g_ctx_categoryIndex];

      const size_t n_items = cat.items.size();
      const size_t sel = idx;

      // If clicked on a real item
      if (sel < n_items) {
        uiOpenPasswordDetails(g_ctx_categoryIndex, sel);
        break;
      }

      String Ls(label ? label : "");

      if (Ls == "[ ADD PASSWORD ]") {
        size_t newPwdIdx = SIZE_MAX;
        if (addPasswordToCategory(g_ctx_categoryIndex, newPwdIdx)) {
          uiOpenPasswordDetails(g_ctx_categoryIndex, newPwdIdx);
        } else {
          uiGoToCategory(g_ctx_categoryIndex);
        }
        uiRenderActiveScreen();
      } else if (Ls == "[ MAX PASSWORDS REACHED ]") {
        waitForButtonB("Limit Reached", "Max passwords is 60", "OK");
      } else if (Ls == "[ EDIT CATEGORY ]") {
        editCategory(g_ctx_categoryIndex);
      } else if (Ls == "[ DELETE CATEGORY ]") {
        deleteCategoryIfEmpty(g_ctx_categoryIndex);
      } else if (Ls == "[ BACK ]") {
        uiGoToMainMenu();
      } else {
        Serial.printf("[UI] CategoryScreen_Main: Unknown label at idx=%u: %s\n",
                    (unsigned)sel, Ls.c_str());
      }
    } break;

    case MenuContext::CategoryScreen_PwdSub: {
      if (g_ctx_categoryIndex >= g_vault.categories.size()) { uiGoToMainMenu(); break; }
      Category& cat = g_vault.categories[g_ctx_categoryIndex];
      size_t pwdIdx = g_ctx_passwordIndex;
      if (pwdIdx >= cat.items.size()) { uiGoToCategory(g_ctx_categoryIndex); break; }

      String key; size_t cI, pI;
      if (getCurrentAccountKey(key, cI, pI)) {
        setReturnState(MenuContext::CategoryScreen_PwdSub, menu.getSelectedIndex(), key);
      }

      if (L == "[ SEND PASSWORD ]") {
        SecureBuf pw;
        if (decrypt_password_bytes(cat.items[pwdIdx], cat.items[pwdIdx].id, pw)) {
          hidKeyboardTypeBytes(pw.b.data(), pw.b.size());
          pw.clear();  // wipes + frees
        } else {
          waitForButtonB("Error", "Decrypt failed", "OK");
          restoreFromReturnState();
        }
      } else if (L == "[ SHOW PASSWORD ]") {
        String pw;
        if (decrypt_password(cat.items[pwdIdx], cat.items[pwdIdx].id, pw)) {
          waitForButtonB("Password", pw.c_str(), "OK");
          for (size_t i = 0; i < pw.length(); ++i) pw.setCharAt(i, 0);
          pw = "";
          restoreFromReturnState();
        } else {
          waitForButtonB("Error", "Decrypt failed", "OK");
          restoreFromReturnState();
        }
      } else if (L == "[ ROTATE PASSWORD ]") {
        if (rotatePasswordItem(g_ctx_categoryIndex, pwdIdx)) {
          waitForButtonB("Info", "Password rotated", "OK");
        }
        restoreFromReturnState();
      } else if (L == "[ SHOW ARCHIVES ]") {
        showArchivesForItem(cat, pwdIdx);
      } else if (L == "[ MOVE TO CATEGORY ]") {
        String key2; size_t cI2, pI2;
        if (getCurrentAccountKey(key2, cI2, pI2)) {
          setReturnState(MenuContext::CategoryScreen_PwdSub, menu.getSelectedIndex(), key2);
        }
        size_t destCidx = SIZE_MAX;
        if (!selectDestinationCategory(g_ctx_categoryIndex, destCidx)) {
          restoreFromReturnState();
          break;
        }
        if (!movePasswordToCategory(g_ctx_categoryIndex, pwdIdx, destCidx)) {
          waitForButtonB("Error", "Move failed", "OK");
          restoreFromReturnState();
          break;
        }
        waitForButtonB("Info", "Moved to destination", "OK");
        uiGoToCategory(g_ctx_categoryIndex);
      } else if (L == "[ EDIT NAME ]") {
        if (editPasswordName(g_ctx_categoryIndex, pwdIdx)) {
          refreshDecryptedItemNames();
          waitForButtonB("Info", "Name updated", "OK");
        }
        restoreFromReturnState();
      } else if (L == "[ DELETE ]") {
        String confirm = runTextInput("Confirm Delete", "Type DEL", 3, TextInputUI::InputMode::STANDARD, false);
        confirm.trim();
        if (confirm == "DEL") {
          deletePassword(g_ctx_categoryIndex, pwdIdx);
          uiGoToCategory(g_ctx_categoryIndex);
          waitForButtonB("Info", "Deleted", "OK");
        } else {
          restoreFromReturnState();
        }
      } else {
        uiGoToCategory(g_ctx_categoryIndex);
      }
    } break;

    case MenuContext::Settings: {
      setReturnState(MenuContext::Settings, menu.getSelectedIndex());
    
      if (L.startsWith("[ PASSWORD SETTING ]")) {
        uiGoToSettingsPassword();
      } else if (L.startsWith("[ INPUT SETTING ]")) {
        uiGoToSettingsInput();
      } else if (L.startsWith("[ PALETTE ")) {
        uiGoToSettingsPalette();
      } else if (L == "[ IMPORT ]") {
        // New: prepare /import + template and reboot into MSC mode
        settingsImportExcel();
        return; 

      } else if (L == "[ EXPORT ]") {
        settingsExportJson();
        return; // reboots into MSC

      } else if (L == "[ UPDATE SECURITY ]") {
        String cur = promptPasscode6("Auth", "Enter current passcode");
        LoadingScope loading("LOADING", "Checking...");
        if (cur.length() != 6) { 
          rebuildSettingsScreen(); return; 
        }
      
        std::vector<uint8_t> Wcur;
        if (!derive_W(cur, g_meta.kdf_salt1, g_meta.kdf_salt2, g_meta.kdf_iters, Wcur)) {
          waitForButtonB("Error", "KDF derive failed", "OK");
          rebuildSettingsScreen(); return;
        }
        if (!check_verifier(Wcur, g_meta.verifier_normal_b64)) {
          waitForButtonB("Error", "Wrong passcode", "OK");
          rebuildSettingsScreen(); return;
        }
        std::fill(Wcur.begin(), Wcur.end(), 0);
      
        uint8_t lvl = 0; uint32_t new_iters = 0;
        if (!promptSecurityLevel(lvl, new_iters, "Security Level")) {
          waitForButtonB("Error", "Canceled", "OK");
          rebuildSettingsScreen(); return;
        }
      
        String p1 = promptPasscode6("New Passcode", "Enter 6-digit");
        String p2 = promptPasscode6("Confirm", "Re-enter");
        
        if (p1 != p2 || p1.length() != 6) {
          waitForButtonB("Error", "Mismatch", "OK");
          rebuildSettingsScreen(); return;
        }
        menu.clearScreen(BLACK);
        
        updateLoading("Deriving key...");
        LCD_EndTransition();
        String rkey = generate_recovery_key_b64();
      
        std::vector<uint8_t> WnNew;
        if (!derive_W(p1, g_meta.kdf_salt1, g_meta.kdf_salt2, new_iters, WnNew)) {
          waitForButtonB("Error", "KDF derive failed", "OK");
          rebuildSettingsScreen(); return;
        }
        String ver_n_b64;
        if (!make_verifier(WnNew, ver_n_b64)) {
          std::fill(WnNew.begin(), WnNew.end(), 0);
          waitForButtonB("Error", "Verifier fail (normal)", "OK");
          rebuildSettingsScreen(); return;
        }
        String ct_n_b64, nonce_n_b64;
        if (!wrap_vault_key(WnNew, g_crypto.vault_key, ct_n_b64, nonce_n_b64)) {
          std::fill(WnNew.begin(), WnNew.end(), 0);
          waitForButtonB("Error", "Wrap fail (normal)", "OK");
          rebuildSettingsScreen(); return;
        }
      
        String pin_plus_rk_new = p1 + rkey;
        std::vector<uint8_t> WrNew;
        if (!derive_W_recovery_only(pin_plus_rk_new, g_meta.kdf_salt1, g_meta.kdf_salt2, new_iters, WrNew)) {
          std::fill(WnNew.begin(), WnNew.end(), 0);
          waitForButtonB("Error", "KDF derive failed (recovery)", "OK");
          rebuildSettingsScreen(); return;
        }
        String ver_r_b64;
        if (!make_verifier(WrNew, ver_r_b64)) {
          std::fill(WnNew.begin(), WnNew.end(), 0);
          std::fill(WrNew.begin(), WrNew.end(), 0);
          waitForButtonB("Error", "Verifier fail (recovery)", "OK");
          rebuildSettingsScreen(); return;
        }
        String ct_r_b64, nonce_r_b64;
        if (!wrap_vault_key(WrNew, g_crypto.vault_key, ct_r_b64, nonce_r_b64)) {
          std::fill(WnNew.begin(), WnNew.end(), 0);
          std::fill(WrNew.begin(), WrNew.end(), 0);
          waitForButtonB("Error", "Wrap fail (recovery)", "OK");
          rebuildSettingsScreen(); return;
        }
      
        g_meta.kdf_iters = new_iters;
        g_meta.verifier_normal_b64 = ver_n_b64;
        g_meta.vault_wrap_normal_ct_b64 = ct_n_b64;
        g_meta.vault_wrap_normal_nonce_b64 = nonce_n_b64;
        g_meta.verifier_recovery_b64 = ver_r_b64;
        g_meta.vault_wrap_recovery_ct_b64 = ct_r_b64;
        g_meta.vault_wrap_recovery_nonce_b64 = nonce_r_b64;
      
        bool saved = saveMeta();
        std::fill(WnNew.begin(), WnNew.end(), 0);
        std::fill(WrNew.begin(), WrNew.end(), 0);
      
        if (!saved) {
          waitForButtonB("Error", "Save failed", "OK");
          rebuildSettingsScreen(); return;
        }
      
        showRecoveryKeyOnce(rkey);
        waitForButtonB("Info", "Security updated", "OK");
        rebuildSettingsScreen();
      } else if (L == "[ ACCESS SDCARD ]") {
        settingsAccessSDCardMode();
        return; // will reboot
      } else if (L == "[ ABOUT ]") {
        showAboutScreen();
        rebuildSettingsScreen();
      } else if (L == "[ LICENSE ]") {
        showLicenseScreen();
        rebuildSettingsScreen();
      } else if (L == "[ PRIVACY ]") {
        showPrivacyScreen();
        rebuildSettingsScreen();
      } else if (L == "[ CREDITS ]") {
        showCreditsMenu();
        rebuildSettingsScreen();
      } else if (L == "[ BACK ]") {
        uiGoToMainMenu();
      }
    } break;

    case MenuContext::Settings_Password: {
      auto promptNum = [&](const char* ttl, uint8_t cur, uint8_t& out)->bool{
        String s = runTextInput(ttl, "0..16", 2, TextInputUI::InputMode::INTEGER, false);
        if (g_ti_canceled) {
          out = cur;
          return false;
        }
        s.trim();
        int v = s.toInt();
        if (v < 0) v = 0;
        if (v > 16) v = 16;
        out = (uint8_t)v;
        return true;
      };

      bool changed = false;
      bool promptHandled = false;
      uint8_t value = 0;
      if (L.startsWith("UPPERCASE")) {
        promptHandled = true;
        changed = promptNum("UPPERCASE", g_settings.uppercase, value);
        if (changed) g_settings.uppercase = value;
      } else if (L.startsWith("LOWERCASE")) {
        promptHandled = true;
        changed = promptNum("LOWERCASE", g_settings.lowercase, value);
        if (changed) g_settings.lowercase = value;
      } else if (L.startsWith("SYMBOL")) {
        promptHandled = true;
        changed = promptNum("SYMBOL", g_settings.symbol, value);
        if (changed) g_settings.symbol = value;
      } else if (L.startsWith("NUMBER")) {
        promptHandled = true;
        changed = promptNum("NUMBER", g_settings.number, value);
        if (changed) g_settings.number = value;
      } else if (L == "[ BACK ]") {
        saveConfig();
        uiGoToSettings();
        break;
      }

      if (changed) {
        saveConfig();
        waitForButtonB("Info", "Saved", "OK");
        settingsPasswordMenu();
        return;
      }
      if (promptHandled) {
        settingsPasswordMenu();
        return;
      }
    } break;

    case MenuContext::Settings_Input: {
      if (L.startsWith("[ INVERT MENU ")) {
        g_settings.invertMenu = g_settings.invertMenu ? 0 : 1;
        saveConfig();
        settingsInputMenu();
        return;
      } else if (L.startsWith("[ INVERT INPUT ")) {
        g_settings.invertInput = g_settings.invertInput ? 0 : 1;
        saveConfig();
        settingsInputMenu();
        return;
      } else if (L == "[ BACK ]") {
        uiGoToSettings();
        break;
      }
    } break;

    case MenuContext::Settings_Palette: {
      if (L == "[ BACK ]") {
        uiGoToSettings();
        break;
      }
      if (idx < UI_PaletteCount()) {
        g_settings.palette = idx;
        UI_SetPalette(idx);
        saveConfig();
        waitForButtonB("Info", "Palette saved", "OK");
        uiGoToSettingsPalette();
        break;
      }
    } break;

    default: break;
  }
}

static void MENU_OnBack() {
  Serial.printf("[MENU] Back ctx=%d\n", (int)g_menuCtx);
  switch (g_menuCtx) {
    case MenuContext::MainMenu:
      // Stay unlocked in main menu
    break;

    case MenuContext::CategoryScreen_Main:
      uiGoToMainMenu();
    break;

    case MenuContext::CategoryScreen_PwdSub:
      uiGoToCategory(g_ctx_categoryIndex);
    break;

    case MenuContext::Settings:
      uiGoToMainMenu();
    break;

    case MenuContext::Settings_Password:
      uiGoToSettings();
    break;

    case MenuContext::Settings_Palette:
      uiGoToSettings();
    break;

    case MenuContext::Settings_Input:
      uiGoToSettings();
    break;

    default:
      uiInvalidate();
    break;
  }
}

// ==== Credits and info screens using the new modal ====
static void showCreditDetail(uint8_t idx) {
  if (idx >= NUM_CREDITS) return;
  const CreditItem& ci = CREDITS[idx];

  // Title is the lib name; subtitle is the first line of license text
  const char* title = ci.name;
  String lic = ci.license;
  int nl = lic.indexOf('\n');
  String subtitle = (nl >= 0) ? lic.substring(0, nl) : lic;

  String body = ci.details;

  // Use the shared menu modal now; Back is allowed
  menu.showInfoModal(title, subtitle.c_str(), body, "[ BACK ]", 21, false);
}

static void showCreditsMenu() {
  // Build items: "Name — first line of license"
  static String labelsStr[16];      // enough for our items
  static const char* labels[16];
  uint8_t count = 0;

  for (uint8_t i = 0; i < NUM_CREDITS && count < 16; ++i) {
    String lic = CREDITS[i].license;
    int nl = lic.indexOf('\n');
    String first = (nl >= 0) ? lic.substring(0, nl) : lic;

    labelsStr[count] = String(CREDITS[i].name) + " (" + first + ")";
    labels[count] = labelsStr[count].c_str();
    ++count;
  }

  labelsStr[count] = "[ BACK ]";
  labels[count] = labelsStr[count].c_str();
  uint8_t backIndex = count;
  ++count;

  menu.clearScreen(BLACK);
  menu.setTitle("Credits");
  menu.setSubTitle("Special Thanks.");
  menu.setMenu(labels, count);
  
  MenuContext savedCtx = g_menuCtx;
  int savedSel = 0;
  g_menuCtx = MenuContext::None;

  pinMode(BTN_SELECT, INPUT_PULLUP); // Select/OK
  pinMode(BTN_BACK, INPUT_PULLUP); // Back
  int lastB = digitalRead(BTN_SELECT);
  int lastA = digitalRead(BTN_BACK);
  bool exitMenu = false;

  while (!exitMenu) {
    menuLoopAuto();

    int b = digitalRead(BTN_SELECT);
    if (lastB == HIGH && b == LOW) {
      int sel = menu.getSelectedIndex();
      if (sel == (int)backIndex) {
        exitMenu = true;
      } else if (sel >= 0 && sel < (int)NUM_CREDITS) {
        showCreditDetail((uint8_t)sel);
        // Repaint the list on return
        menu.clearScreen(BLACK);
        menu.setTitle("SETTINGS");
        menu.setSubTitle("Credits");
        menu.setMenu(labels, count);
        menu.setSelectedIndex(sel); // keep selection on last viewed
      }
    }
    lastB = b;

    int a = digitalRead(BTN_BACK);
    if (lastA == HIGH && a == LOW) {
      exitMenu = true;
    }
    lastA = a;

    delay(5);
  }

  g_menuCtx = savedCtx;
  menu.setSelectedIndex(savedSel);
  menu.redrawHeader();
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

// ==== Loading UI wrappers ====
static void showWelcomeInfoScreen() {
  const char* title = "WELCOME";
  const char* subtitle = "Information";
  String content =
    "Upon your first login, you will be prompted to enter a unique 6-digit PASSCODE. "
    "This code is crucial as it is the sole key to decrypting your device's contents. "
    "After successfully entering and repeating your 6-digit PASSCODE, a RECOVERY code will be displayed. "
    "This RECOVERY code is equally important, as it is essential for data backup and recovery. "
    "Each device possesses a distinct secret, so to transfer your data to another device, "
    "both your 6-digit PASSCODE and the RECOVERY code will be required.";

  // Using the new shared modal (Back disabled)
  menu.showInfoModal(title, subtitle, content, "[ NEXT TO PASSCODE ]", 21, true);
}


static void showAboutScreen() {
  const char* title = "About";
  const char* subtitle = "This device detail";
  String content =
    "This offline password vault by Crocpix Enterprise stores your data only on the SD card and never connects to the internet. Passwords are protected with AES‑256‑GCM encryption and device‑bound keys derived from your 6‑digit passcode and a per‑device secret, so copying the SD card alone cannot decrypt your vault. A Recovery Key lets you restore or migrate if needed. Firmware updates must be officially signed, reducing the risk of tampering. Keep your passcode and Recovery Key safe-without them, your encrypted data cannot be recovered. For new release visit https://github.com/limkokleong1985/pocket-pass/releases";
  menu.showInfoModal(title, subtitle, content, "[ BACK ]", 21, false);
}

static void showLicenseScreen() {
  const char* title = "License";
  const char* subtitle = "Crocpix Enterprise";
  String content =
    "This firmware is licensed under Apache-2.0. https://github.com/limkokleong1985/pocket-pass";
  menu.showInfoModal(title, subtitle, content, "[ BACK ]", 21, false);
}

static void showPrivacyScreen() {
  const char* title = "Privacy Notice";
  const char* subtitle = "Please read.";
  String content =
    "This device operates entirely offline. Your data is stored locally on the device's SD card and is never transmitted to Crocpix Enterprise or any third party. Backups are created by manually copying the SD card; restoring on another device requires your recovery code to decrypt. Crocpix Enterprise does not collect, access, or store your data. Keep your recovery code safe; without it, encrypted data cannot be recovered. For new release visit https://github.com/limkokleong1985/pocket-pass/releases";
  menu.showInfoModal(title, subtitle, content, "[ BACK ]", 21, false);
}

static void buildMainMenuScreenUI() {
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Password Manager");
  menu.setSubTitle("Categories");

  static const char* items[64];
  uint8_t count = 0;
  size_t toShow = min(g_vault.categories.size(), MAX_CATEGORIES);
  for (size_t i = 0; i < toShow && count < 64; ++i) {
    items[count++] = g_vault.categories[i].name.c_str();
  }

  if (g_vault.categories.size() < MAX_CATEGORIES) items[count++] = "[ ADD CATEGORY ]";
  else items[count++] = "[ MAX CATEGORIES REACHED ]";
  items[count++] = "[ SETTING ]";

  menu.setMenu(items, count);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  g_menuCtx = MenuContext::MainMenu;
  g_menu_done = false;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildCategoryMainScreenUI(size_t cidx) {
  if (cidx >= g_vault.categories.size()) {
    g_state = UiState::MainMenu;
    g_activePassword = SIZE_MAX;
    buildMainMenuScreenUI();
    uiMarkRendered();
    return;
  }

  Category& cat = g_vault.categories[cidx];
  g_ctx_categoryIndex = cidx;
  g_menuCtx = MenuContext::CategoryScreen_Main;
  g_menu_done = false;

  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  static char tbuf[64];
  size_t n = min(sizeof(tbuf) - 1, (size_t)cat.name.length());
  memcpy(tbuf, cat.name.c_str(), n);
  tbuf[n] = 0;
  menu.setTitle(tbuf);
  menu.setSubTitle("List Of Passwords");

  static const char* items[64];
  uint8_t count = 0;
  const size_t n_items = min(cat.item_names_decrypted.size(), (size_t)MAX_PASSWORDS_PER_CATEGORY);
  for (size_t i = 0; i < n_items && count < 64; ++i) items[count++] = cat.item_names_decrypted[i].c_str();
  if (cat.items.size() < MAX_PASSWORDS_PER_CATEGORY) items[count++] = "[ ADD PASSWORD ]";
  else items[count++] = "[ MAX PASSWORDS REACHED ]";
  items[count++] = "[ EDIT CATEGORY ]";
  if (cat.items.empty()) items[count++] = "[ DELETE CATEGORY ]";
  items[count++] = "[ BACK ]";

  menu.setMenu(items, count);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildCategoryPasswordScreenUI(size_t cidx, size_t pidx) {
  if (cidx >= g_vault.categories.size()) {
    g_state = UiState::MainMenu;
    g_activePassword = SIZE_MAX;
    buildMainMenuScreenUI();
    uiMarkRendered();
    return;
  }
  Category& cat = g_vault.categories[cidx];
  if (pidx >= cat.items.size()) {
    g_activePassword = SIZE_MAX;
    buildCategoryMainScreenUI(cidx);
    uiMarkRendered();
    return;
  }

  g_ctx_categoryIndex = cidx;
  g_ctx_passwordIndex = pidx;
  g_menuCtx = MenuContext::CategoryScreen_PwdSub;

  LCD_BeginTransition();
  menu.clearScreen(BLACK);

  static char tbuf[64];
  if (pidx < cat.item_names_decrypted.size()) {
    const String& name = cat.item_names_decrypted[pidx];
    size_t n = min(sizeof(tbuf) - 1, (size_t)name.length());
    memcpy(tbuf, name.c_str(), n);
    tbuf[n] = 0;
  } else {
    strncpy(tbuf, "(item)", sizeof(tbuf) - 1);
    tbuf[sizeof(tbuf) - 1] = 0;
  }
  menu.setTitle(tbuf);

  static char sbuf[160];
  String pw;
  if (decrypt_password(cat.items[pidx], cat.items[pidx].id, pw)) {
    size_t total = pw.length();
    size_t n_copy = min((size_t)4, total);
    size_t pos = 0;
    for (; pos < n_copy && pos < sizeof(sbuf) - 1; ++pos) sbuf[pos] = pw[(int)pos];
    size_t remain = total > n_copy ? total - n_copy : 0;
    size_t to_mask = min(remain, sizeof(sbuf) - 1 - pos);
    for (size_t i = 0; i < to_mask; ++i) sbuf[pos++] = '*';
    sbuf[pos] = 0;
    for (size_t i = 0; i < pw.length(); ++i) pw.setCharAt(i, 0);
    pw = "";
  } else {
    strncpy(sbuf, "<decrypt err>", sizeof(sbuf) - 1);
    sbuf[sizeof(sbuf) - 1] = 0;
  }
  menu.setSubTitle(sbuf);

  static const char* pitems[8] = {
    "[ SEND PASSWORD ]",
    "[ SHOW PASSWORD ]",
    "[ ROTATE PASSWORD ]",
    "[ SHOW ARCHIVES ]",
    "[ EDIT NAME ]",
    "[ MOVE TO CATEGORY ]",
    "[ DELETE ]",
    "[ BACK ]"
  };
  menu.setMenu(pitems, 8);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildSettingsMenuUI() {
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Setting");
  menu.setSubTitle(firmwareVersion);

  static char paletteBuf[32];
  snprintf(paletteBuf, sizeof(paletteBuf), "[ PALETTE %s ]", UI_PaletteName(g_settings.palette));
  static const char* items[12];
  items[0] = "[ PASSWORD SETTING ]";
  items[1] = "[ INPUT SETTING ]";
  items[2] = paletteBuf;
  items[3] = "[ IMPORT ]";
  items[4] = "[ EXPORT ]";
  items[5] = "[ UPDATE SECURITY ]";
  items[6] = "[ ACCESS SDCARD ]";
  items[7] = "[ ABOUT ]";
  items[8] = "[ LICENSE ]";
  items[9] = "[ PRIVACY ]";
  items[10] = "[ CREDITS ]";
  items[11] = "[ BACK ]";
  menu.setMenu(items, 12);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  g_menuCtx = MenuContext::Settings;
  g_menu_done = false;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildSettingsPasswordMenuUI() {
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Password setting");
  menu.setSubTitle("Edit password setting");

  static char upBuf[24], loBuf[24], syBuf[24], nuBuf[24];
  snprintf(upBuf, sizeof(upBuf), "UPPERCASE %u", g_settings.uppercase);
  snprintf(loBuf, sizeof(loBuf), "LOWERCASE %u", g_settings.lowercase);
  snprintf(syBuf, sizeof(syBuf), "SYMBOL %u", g_settings.symbol);
  snprintf(nuBuf, sizeof(nuBuf), "NUMBER %u", g_settings.number);
  static const char* items[5];
  items[0] = upBuf;
  items[1] = loBuf;
  items[2] = syBuf;
  items[3] = nuBuf;
  items[4] = "[ BACK ]";
  menu.setMenu(items, 5);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  g_menuCtx = MenuContext::Settings_Password;
  g_menu_done = false;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildSettingsInputMenuUI() {
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Input setting");
  menu.setSubTitle("Edit input setting");

  static char menuBuf[28], inputBuf[28];
  snprintf(menuBuf, sizeof(menuBuf), "[ INVERT MENU %s ]", g_settings.invertMenu ? "ON" : "OFF");
  snprintf(inputBuf, sizeof(inputBuf), "[ INVERT INPUT %s ]", g_settings.invertInput ? "ON" : "OFF");
  static const char* items[3];
  items[0] = menuBuf;
  items[1] = inputBuf;
  items[2] = "[ BACK ]";
  menu.setMenu(items, 3);
  menu.setSelectedIndex(0);
  LCD_EndTransition();
  g_menuCtx = MenuContext::Settings_Input;
  g_menu_done = false;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void buildSettingsPaletteMenuUI() {
  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("Color palette");
  menu.setSubTitle("Choose a theme");

  const uint8_t paletteCount = UI_PaletteCount();
  static String labelsStr[32];
  static const char* items[32];
  uint8_t count = paletteCount;
  if (count > 31) count = 31;
  for (uint8_t i = 0; i < count; ++i) {
    labelsStr[i] = (i == g_settings.palette) ? String("* ") + UI_PaletteName(i) : UI_PaletteName(i);
    items[i] = labelsStr[i].c_str();
  }
  labelsStr[count] = "[ BACK ]";
  items[count] = labelsStr[count].c_str();
  ++count;

  menu.setMenu(items, count);
  menu.setSelectedIndex(g_settings.palette);
  LCD_EndTransition();
  g_menuCtx = MenuContext::Settings_Palette;
  g_menu_done = false;
  menu.setOnSelect(MENU_OnSelect);
  menu.setOnBack(MENU_OnBack);
}

static void uiRenderActiveScreen() {
  if (!g_crypto.unlocked) return;
  if (!uiRenderStateChanged()) return;

  switch (g_state) {
    case UiState::MainMenu:
      g_activePassword = SIZE_MAX;
      buildMainMenuScreenUI();
      break;

    case UiState::CategoryScreen:
      if (g_activePassword != SIZE_MAX) buildCategoryPasswordScreenUI(g_activeCategory, g_activePassword);
      else buildCategoryMainScreenUI(g_activeCategory);
      break;

    case UiState::Settings:
      buildSettingsMenuUI();
      break;

    case UiState::Settings_Password:
      buildSettingsPasswordMenuUI();
      break;

    case UiState::Settings_Palette:
      buildSettingsPaletteMenuUI();
      break;

    case UiState::Settings_Input:
      buildSettingsInputMenuUI();
      break;

    default:
      break;
  }

  uiMarkRendered();
}

static void buildAndShowMainMenu() {
  Serial.println("[UI] buildAndShowMainMenu");
  uiGoToMainMenu();
  uiRenderActiveScreen();
}

static void categoryScreen(size_t cidx) {
  Serial.printf("[UI] categoryScreen cidx=%u\n", (unsigned)cidx);
  uiGoToCategory(cidx);
  uiRenderActiveScreen();
}

static uint8_t showUnlockFailedMenu() {
  bool locked = auth_isLockedOut();

  LCD_BeginTransition();
  menu.clearScreen(BLACK);
  menu.setTitle("UNLOCK");

  if (!locked) {
    menu.setSubTitle("Authentication failed");
    static const char* items[] = { "[ Retry Passcode ]", "[ Enter Recovery Mode ]" };
    constexpr uint8_t ITEM_COUNT = sizeof(items) / sizeof(items[0]);
    menu.setMenu(items, ITEM_COUNT);
  } else {
    menu.setSubTitle("Too many attempts");
    static const char* items[] = { "[ Enter Recovery Mode ]" };
    menu.setMenu(items, 1);
  }
  LCD_EndTransition();

  g_unlock_failed_done = false;
  g_unlock_failed_choice = 2;

  menu.setOnSelect(UNLOCKFAILED_OnSelect);
  menu.setOnBack(UNLOCKFAILED_OnBack);

  while (!g_unlock_failed_done) menuLoopAuto();

  menu.setOnSelect(nullptr);
  menu.setOnBack(nullptr);

  if (locked) return 1;
  return g_unlock_failed_choice;
}

static void settingsMenu() {
  Serial.println("[UI] settingsMenu");
  uiGoToSettings();
  uiRenderActiveScreen();
}

static void settingsPasswordMenu() {
  Serial.println("[UI] settingsPasswordMenu");
  uiGoToSettingsPassword();
  uiRenderActiveScreen();
}

static void settingsPaletteMenu() {
  Serial.println("[UI] settingsPaletteMenu");
  uiGoToSettingsPalette();
  uiRenderActiveScreen();
}

static void settingsInputMenu() {
  Serial.println("[UI] settingsInputMenu");
  uiGoToSettingsInput();
  uiRenderActiveScreen();
}

static void uiTick() {
  if (!g_crypto.unlocked) return;
  uiRenderActiveScreen();
  menuLoopAuto();
}
