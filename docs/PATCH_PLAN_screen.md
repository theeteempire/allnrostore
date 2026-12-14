# خطة تنفيذ: إطفاء الشاشة مع استمرار النقل

## الهدف
تُطفأ الشاشة تلقائياً عند الخمول أثناء وجود نقل نشط، ويستمر النقل، ويعود العرض بضغطة أي زر.

## التعديلات المطلوبة (main.c + transfer_server.c + mtp_server.c)

1. دالة استعلام موحّدة:
   c
   bool xfer_active(void);   /* true إن كان هناك نقل MTP أو HTTP أو رفع/تنزيل نشط */

   - في transfer_server.c: ترجع true إذا كان job_count>0 مع bytes_done<bytes_total.
   - في mtp_server.c: ترجع true إذا كانت الحالة ST_TRANSFER.

2. منع السكون أثناء النقل (main.c داخل الحلقة، كل ~500 ms):
   c
   static bool sleep_disabled = false;
   bool act = xfer_active();
   if (act != sleep_disabled) { appletSetAutoSleepDisabled(act); sleep_disabled = act; }

3. شاشة مطفأة بعد خمول:
   c
   if (act && idle_ms > 8000) {
       if (!screen_off) { screen_off = true; /* إطفاء الإضاءة إن توفرت API متحققة */ }
       svcSleepThread(100ms);   /* لا رسم، النقل مستمر */
       if (padGetButtons(...) != 0) { screen_off = false; /* إعادة الرسم */ }
       continue;
   }

4. التحقق من API الإضاءة قبل الاستخدام:
   - grep في DEVKITPRO/libnx/include/switch/applet.h عن Backlight/Display/Lcd.
   - إن لم توجد، يكفي إيقاف الرسم (الشاشة تبقى بآخر إطار لكن المعالج يتفرّغ للنقل).

## الاختبار
1. بدء نقل 6 GB عبر USB أو 7777.
2. انتظار 8 ثوانٍ بلا لمس → يجب أن تتوقف الواجهة عن التحديث (والشاشة تُطفأ إن توفرت API).
3. التأكد من استمرار النقل (سرعة ثابتة في /api/status).
4. ضغط أي زر → تعود الواجهة.
