# الخطة الكاملة: ما مشيناه حتى هنا + ماذا نفعل في الجلسة الثانية

> مرجع دائم. اقرأه كاملاً قبل أي عمل.
> تاريخ الكتابة: 2026-12-14 · آخر حالة مثبتة: `All NRO Store 4.4.40` على البطاقة.

---

# الجزء الأول: المسار الذي مشيناه (بالترتيب والأدلة)

## 0) نقطة البداية

- استلمت المشروع من جلسة OpenCode تالفة، عبر نسخة `opencode-backup-20261209-214041.zip`
  (591 MB: `opencode.db` + `recovered.db` + `work.db` + salvage JSON). قُرِئت للقراءة فقط.
- تم بناء خريطة العمل: `All NRO Store` (كان `SW2 Store`)، `kaiHEN`، فيرموير ESP32 موحّد
  0.9.7/0.9.8، كتالوج، `turbo`، `N Launcher`.
- الأدوات المتاحة: واجهة HTTP للأداة على `:7777` (list/dl/ul/create/delete) + `SW2Transfer` على `:6967`.

## 1) أول قياس حقيقي للسرعة

- رفعنا ملف 343 MB عبر MTP العادي، وقرأنا لوغ التطبيق نفسه:
  `rx: 263 MiB, 857 ms elapsed, 677 ms in SD, 306 MiB/s`
- **الاستنتاج الأول (مهم جداً):** ناقل الجهاز سريع (306 MiB/s). أي بطء لاحق ليس من التطبيق.

## 2) اكتشاف حد 4 GiB (وأزمة بيانات)

- جرّب المستخدم نقل ملفات ألعاب: `SUPER MARIO ODYSSEY .nup` (4.96 GB) ثم `KirbySwitch2.nup` (14.37 GB).
- النتيجة الثابتة: `declared <size>` ثم `rx r=-4 got=0 posts=1` ثم `Transfer aborted by host`.
- **السبب:** عميل MTP في ويندوز (WPD) يستخدم حجماً 32-bit ولا يقبل ملفاً ≥ 4 GiB.
- **حادثة:** Explorer يحذف الملف الهدف قبل الكتابة فوقه؛ وحين أُجهض النقل ضاع الأصل (4.7 GB).
  → وُثّقت كخلل أمان وأُصلحت في 4.4.39.

## 3) الإصلاحات الثلاثة المتتابعة (كلها منشورة)

| الإصدار | التغيير | الدليل |
|---|---|---|
| **4.4.38** | إيقاف خادم Wi‑Fi `:7777` تلقائياً أثناء وضع USB وإعادته عند الإيقاف (مصدر تنافس على المعالج والقرص) | CI ناجح |
| **4.4.39** | كل حذف MTP ينتقل إلى `sdmc:/allnrostore/trash/` (3 أيام) + تحذير صريح لأي إرسال ≥ 4 GiB | عثرنا لاحقاً على ملف 360 MB محفوظ في السلة |
| **4.4.40** | `ALIGN_BLK` من 64 KiB إلى **1 MiB** في `mtp.c` (كتابة/قراءة أكبر للبطاقة) | قياسات أدناه |

## 4) القياسات (كلها على العتاد، لا تقديرات)

| القياس | 4.4.39 | **4.4.40** |
|---|---:|---:|
| push 6.0 GiB (حزمة 16 MiB) | 176.0 MiB/s | **194.9 MiB/s** |
| pull 6.0 GiB | 162.1 | **168.3** |
| push 343 MB | 167 | **218.6** |
| pull 343 MB | 124 | **187.7** |
| ناقل الجهاز | — | 306 MiB/s |

- حجم الحزمة الأمثل: **16 MiB** (8→161، 16→195، 32→103).
- جرّبنا 4.4.41 (مخازن DMA 16 MiB) → **أسوأ** (push 165.5)، فأُعيد الجهاز إلى 4.4.40.

## 5) عميل Turbo (السرعة العالية)

- كتبنا `tools/turbo-client/turbo_client.py` فوق أوامر المورّد `0x9F01…0x9F0A`
  (SetPath/Open/WriteChunk/ReadChunk/Commit/List/Info/Mkdir/Delete/Abort) بأحجام **64-bit**.
- تحقّق: دورة كاملة 17 MB بـ **SHA-256 مطابق**، و6.0 GiB بنجاح (تجاوز حد 4 GiB).
- يحتاج **WinUSB** على الكمبيوتر (Zadig، مرة واحدة).
- الثمن: Explorer لا يرى الجهاز أثناء ربط WinUSB.

## 6) حادثة ويندوز (Port Reset Failed)

- بعد ربط WinUSB ظهرت: `Unknown USB Device (Port Reset Failed)` وتوقف كل شيء.
- التشخيص: عقدة منفذ تالفة + حزم Zadig (`oem52.inf`, `oem77.inf`).
- الحل (سكربتات جاهزة): `fix-usb-port.ps1` (إزالة العقدة) + `reset-usb-driver.ps1`
  (حذف حزم WinUSB + `pnputil /scan-devices`) → عاد مشغّل MTP الأصلي وعاد Explorer.

## 7) محاولة WPD (للوصول إلى > 4 GiB بلا إضافات)

- كُتب `wpd_copy.ps1` بـ C# COM interop، وصُحّح 6 مرات حتى الترجمة.
- النتائج: `PortableDeviceApiLib.PortableDeviceManager` غير مسجّل؛ CLSID `0af10cec…` غير مثبّت؛
  المسجّل `PortableDeviceAutomation.Factory` يفشل بـ **E_ACCESSDENIED** (حتى كمسؤول، 32/64-bit).
- **الاستنتاج:** COM/WPD مسدود على هذا الويندوز. المسار مغلق.

## 8) الحدود المعمارية التي أُثبتت (لا تُعاد)

| الحل | السبب |
|---|---|
| **MSC** (قرص USB بحرف) | نظام exFAT مُثبَّت على البطاقة؛ العرض الخام يفسده. صورة قرص لا تفيد. |
| **RNDIS/NCM** (شبكة عبر USB) | sockets النظام لا تقبل حقن واجهة ⇒ يلزم ARP/IP/TCP كاملة (~3000 سطر). |
| **WCID** (إعلان توافق WinUSB من الجهاز) | يحتاج رد على طلبات EP0، و`GetCtrlInCompletionEvent` **يفشل** على Switch 2 (2293-0605). |
| **> 4 GiB عبر Explorer** | حد عميل ويندوز نفسه؛ المرجع NS2xUSBDirect يعاني منه (تحققه على Linux/Dolphin). |

## 9) التثبيت والإصدار

- إصدار GitHub: **v4.4.40** منشور بأصل `allnrostore.nro`.
- على البطاقة: `allnrostore.nro` (4.4.40، `dc0ba5ba…`) + نسخة احتياطية قابلة للتشغيل
  `allnrostore-4.4.40-backup.nro`.
- التوثيق: `D:\opencode-work\SESSION_20261214.md` و`FINAL_20261214.md` و`docs/` في المستودع.
- الفرع: `feature/sort-by-downloads` — HEAD `6626708` (خطوة PID الأولى، CI ناجح، غير مفعّلة).

## 10) الحالة الحالية المثبتة

| العنصر | الحالة |
|---|---|
| التطبيق | 4.4.40 (الأسرع) |
| مشغّل USB | **MTP الأصلي** (Explorer + NS2xUSBDirect يعملان) |
| WinUSB | **غير مربوط** ⇒ عميل Turbo متوقف حالياً |
| 7777 | متاح عند تشغيل التطبيق (قناة نقل مضمونة) |
| المخازن | سلة المحذوفات تعمل · نسخة احتياطية على البطاقة |

---

# الجزء الثاني: خطة الجلسة الثانية (الواجهة المركّبة)

## الهدف بدقة

**يبقى Explorer موصولاً دائماً** (واجهة MTP)، وفي نفس الوقت تعمل قناة بيانات سريعة
(واجهة مورّد + WinUSB = 195 MiB/s، > 4 GiB) — **بلا تبديل هوية ولا فصل ولا أزرار**.

## لماذا هذا ممكن (الأساس التقني)

ويندوز يربط مشغّلاً **لكل واجهة** في الجهاز المركّب، لا للجهاز كله:
- واجهة 0: Still Image (MTP) → مشغّل WPD المدمج → Explorer.
- واجهة 1: Vendor class `0xFF` + نقطتا bulk → WinUSB (ربط مرة واحدة) → عميل Turbo.

## القيود والمجهول

- `MAX_INTERFACE_SLOTS` في النقل = 4، لكن **لم يُختبر** تسجيل أكثر من واجهة على Switch 2.
  هذا هو المجهول الأول — يُحسم في الخطوة 4.
- ربط WinUSB للواجهة 1 يحتاج Zadig **مرة واحدة** (حزمة موقّعة + UAC)؛ بعده لا يُطلب شيء.
- أثناء التطوير: لا تنشر شيئاً قبل نجاح CI + وجود نسخة احتياطية قابلة للتشغيل.

## الخطوات بالتفصيل

### الخطوة 0 — تحقق من الحالة الابتدائية (5 دقائق)
1. على الكونسول: افتح All NRO Store → `L` → تبويب Wi-Fi (يجب أن يعمل `:7777`).
2. من الكمبيوتر: `curl http://<ip>:7777/api/status` → يجب أن يقول `version 4.4.40`.
3. تأكد من وجود `/switch/allnrostore/allnrostore-4.4.40-backup.nro` (نسخة الرجوع).
4. تأكد أن WinUSB غير مربوط: `python turbo_client.py info` يجب أن يفشل بـ access denied.

### الخطوة 1 — فرع مستقل
```powershell
cd D:\opencode-work\sw2store-fix
git checkout -b feature/composite-usb
```

### الخطوة 2 — دراسة مسار الواجهة الحالي
الملف: `source/usbmtp/usb_transport.c`
- `fill_descs()` (سطر ~243): تبني واجهة واحدة + 3 نقاط.
- `append_config()` (~291): ترسل الواصفات بترتيب محدد لكل سرعة.
- `setup_device()` (~346): تسجيل واجهة واحدة + 3 نقاط ثم `usbDsEnable()`.
- `register_interface()` (~148)، `register_endpoint()` (~169).
- `g_ep_in/g_ep_out/g_ep_irq` هي النقاط المستخدمة في القراءة/الكتابة.

### الخطوة 3 — التعديل المطلوب (الأساس)
1. إضافة بنية واصفات ثانية للواجهة المورّدة:
   ```c
   /* واجهة 1: vendor 0xFF، نقطتا bulk، بلا irq */
   intf1.bInterfaceNumber   = slot + 1;
   intf1.bNumEndpoints      = 2;
   intf1.bInterfaceClass    = 0xFF;
   intf1.bInterfaceSubClass = 0x00;
   intf1.bInterfaceProtocol = 0x00;
   in1/out1.bEndpointAddress = 0x81/0x01 (أو أرقام متاحة بعد نقاط MTP)
   ```
2. تسجيل واجهتين: `usbDsRegisterInterface` مرتين، ولكل واحدة `AppendConfigurationData`
   بواصفاتها ونقاطها (يمكن استخدام `append_raw` الحالي).
3. تسجيل 5 نقاط: 3 لـMTP + 2 للمورّد، وحفظ مؤشرات مستقلة:
   `g_ep_in/out/irq` (MTP) و`g_v_ep_in/out` (المورّد).
4. تغيير `bNumEndpoints` للواجهة 0 = 3 كما هو.
5. لا تلمس مسار القراءة/الكتابة الحالي (MTP) مطلقاً في هذه الخطوة.

### الخطوة 4 — البناء والتحقق (CI فقط)
```powershell
git add -A; git commit -m "usb: composite device with MTP + vendor interface (step 1)"
git push origin feature/composite-usb
gh run list --limit 1 --json databaseId,conclusion
```
- إذا فشل البناء: أصلح ثم أعد. **لا تنشر.**
- إذا نجح: انتقل للخطوة 5.

### الخطوة 5 — نشر تجريبي محكوم
1. نزّل الـNRO من CI:
   `gh run download <run> -R theeteempire/allnrostore -D <dir>`
2. انسخه إلى البطاقة عبر 7777 (طريقة مجرّبة):
   ```powershell
   Invoke-WebRequest -Method POST "http://<ip>:7777/api/create?path=/switch/allnrostore/allnrostore-test.nro&size=<n>&x=agent"
   curl.exe -X PUT --data-binary "@<nro>" "http://<ip>:7777/ul/switch/allnrostore/allnrostore-test.nro"
   ```
   **لا تستبدل** `allnrostore.nro` — ضعه باسم `allnrostore-test.nro` (يظهر في hbMenu).
3. على الكونسول: شغّل `allnrostore-test` → `L` → USB → `Y`.
4. **معيار القبول الأول:** يظهر في Explorer كجهاز MTP (الواجهة 0 تعمل)، وفي Device Manager
   يظهر **جهازان** لنفس VID/PID: WPD + (واجهة مورّد بلا مشغّل بعد).

### الخطوة 6 — ربط WinUSB للواجهة المورّدة فقط
1. في Zadig: Options → List All Devices → اختر **الواجهة `MI_01`** (وليس الجهاز كاملاً).
2. Install Driver (WinUSB) → UAC.
3. **معيار القبول الثاني:** Explorer **ما زال** يرى الجهاز (لم يُفصل) — هذه هي اللحظة الحاسمة.

### الخطوة 7 — تعديل عميل Turbo
الملف: `tools/turbo-client/turbo_client.py`
- في `find_device()`: اختر الواجهة التي تحمل **`MI_01`** (أو التي فئتها `0xFF`) بدل أول واجهة.
- أضف خياراً `--interface 1` واحتياطياً للاختيار التلقائي.
- **معيار القبول الثالث:** `python turbo_client.py info` ينجح **بينما Explorer مفتوح** على نفس الجهاز.

### الخطوة 8 — الاختبار النهائي
1. انسخ 6.0 GiB عبر Turbo **بينما Explorer يعرض البطاقة** (لا فصل، لا خطأ).
2. قِس: المتوقع 195 MiB/s (لا يجب أن ينخفض).
3. جرّب في نفس الوقت تصفح مجلد في Explorer (يجب أن يعمل — القناة الثانية مستقلة).
4. تحقق SHA-256 للملف بعد النقل.

### الخطوة 9 — التثبيت النهائي
1. بعد نجاح كل المعايير: انسخ إلى `allnrostore.nro` الرسمي،
2. حدّث `README`/`docs` بالطريقة الجديدة،
3. أنشئ إصدار GitHub (مثلاً **v4.5.0**) مع الأصل،
4. وثّق في `D:\opencode-work` أن الإعداد النهائي = واجهة MTP دائمة + قناة WinUSB للبيانات.

## سبل الرجوع (يجب الالتزام)

| الحالة | الإجراء |
|---|---|
| فشل البناء | لا شيء يُنشر — عدّل وأعد |
| الجهاز لا يظهر بعد النشر التجريبي | شغّل `allnrostore-4.4.40-backup.nro` من hbMenu، واحذف نسخة الاختبار |
| Explorer انفصل بعد ربط WinUSB | `reset-usb-driver.ps1` (يعيد MTP) — تمت تجربته ويعمل |
| Port Reset Failed | `fix-usb-port.ps1` ثم `reset-usb-driver.ps1` |
| 7777 لا يعمل | أعد تشغيل التطبيق؛ أثناء USB mode يتوقف Wi‑Fi (مقصود) |

## معايير النجاح النهائية (قابلة للقياس)

1. Explorer يرى الجهاز **دائماً** ولا ينقطع أثناء النقل.
2. `turbo_client info` يعمل في نفس اللحظة.
3. نقل 6.0 GiB ≥ 190 MiB/s مع SHA مطابق.
4. لا حاجة لأي إجراء من المستخدم — لا Zadig، لا ازدواج، لا انتظار.

## إن فشل المجهول الأول (رفض usb:ds لواجهتين)

البديل الجاهز: خطة **الهوية المزدوجة PID** — `057E:201D` للـMTP و`057E:201E` للـWinUSB،
مع تبديل تلقائي بعد **5 ثوانٍ** خمول. القاعدة الأولى منفّذة أصلاً (`g_pid` + `tp_set_pid`،
commit `6626708`). الفرق أن هذه الطريقة **تُفصل Explorer للحظات**، وهي أقل جودة من المركّبة.

---

# ملحق: أوامر ومسارات سريعة

```
التطبيق      : D:\opencode-work\sw2store-fix  (فرع feature/sort-by-downloads)
العميل       : C:\Users\theet\Desktop\New folder\turbo_client.py
أدوات الإصلاح: C:\Users\theet\OneDrive\Documents\deepseek-harness\default-workspace\
               reset-usb-driver.ps1 · fix-usb-port.ps1 · fix-usb-driver.ps1
التوثيق      : D:\opencode-work\SESSION_20261214.md · FINAL_20261214.md
الإصدار      : https://github.com/theeteempire/allnrostore/releases/tag/v4.4.40
الكونسول     : 192.168.178.216  ·  :7777 (HTTP)  ·  USB: 057E:201D
```
