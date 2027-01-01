/* MSM8226 (Lumia 640 / dempsey) HS-USB ADB logcat gadget.
 *
 * Implements a self-contained ChipIdea (qcom,ci-hdrc) USB device controller
 * driver speaking the Android Debug Bridge (ADB) wire protocol so that
 * kernel boot logs, kprintf, printf and panic output can be read directly
 * with `adb logcat`.
 */
#ifndef _MSM8226_DEMPSEY_USB_H_
#define _MSM8226_DEMPSEY_USB_H_

void dempsey_usb_log_putc(char c);
void dempsey_usb_init(void);
int dempsey_usb_ready(void);
void dempsey_usb_poll(void);

#endif /* _MSM8226_DEMPSEY_USB_H_ */
