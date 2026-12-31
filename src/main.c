#include "CH58x_common.h"
#include "CH58x_sys.h"
#include "CH58xBLE_LIB.h"

#include "leddrv.h"
#include "button.h"
#include "bmlist.h"
#include "resource.h"
#include "animation.h"
#include "font.h"
#include "font3x5.h"
#if HW_KEY_COUNT == 4
#include "auxbtn.h"
#endif
#include "game.h"
#include "flappy.h"
#include "pong.h"
#include "life.h"
#include "build_stamp.h"

/* Defined in life.c: while active, TMR0_IRQHandler drives the display from
 * these four PWM bit-planes instead of the 1-bit framebuffer. */
extern volatile uint8_t  life_gray_active;
extern volatile uint32_t life_gray_dir[8][LED_COLS / 2][2];
extern volatile uint16_t life_gray_it[8][LED_COLS / 2];
extern uint32_t life_gray_out[LED_COLS / 2][2];
extern uint32_t life_gray_mask[2];

#include "power.h"
#include "data.h"
#include "config.h"
#include "debug.h"

#include "ble/setup.h"
#include "ble/profile.h"
#ifdef OTA_ENABLED
#include "ble/ota.h"
#endif

#include "usb/usb.h"
#include "legacyctrl.h"

#ifdef OTA_ENABLED
// Image validity marker — IAP checks this to confirm valid firmware
const uint32_t Address = 0xFFFFFFFF;
__attribute__((aligned(4))) uint32_t Image_Flag __attribute__((section(".ImageFlag"))) = (uint32_t)&Address;

// Current image slot tracker
unsigned char CurrImageFlag = 0xff;

// Whether ota_confirm_boot() has run this session, to avoid duplicate writes
static uint8_t ota_confirmed = 0;
static uint8_t ota_display_active = 0;

static void ReadImageFlag(void)
{
	OTADataFlashInfo_t p_image_flash;
	EEPROM_READ(OTA_DATAFLASH_ADD, &p_image_flash, 4);
	CurrImageFlag = p_image_flash.ImageFlag;
	if((CurrImageFlag != IMAGE_A_FLAG) && (CurrImageFlag != IMAGE_B_FLAG))
		CurrImageFlag = IMAGE_A_FLAG;
}

/*********************************************************************
 * @fn      ota_confirm_boot
 *
 * @brief   Marks the current boot as confirmed-good, per the direct-xip
 *          revert scheme (see src/ble/ota.h, modeled after MCUboot's
 *          revert mechanism: docs.mcuboot.com/design.html#direct-xip-ram-load-revert).
 *
 *          IAP sets BootPending before jumping into this slot. If APP
 *          never reaches this call before the next reset, IAP treats
 *          the previous boot as failed and reverts to the other slot.
 *
 *          Only writes to flash if not already confirmed, to avoid
 *          unnecessary EEPROM wear on every boot.
 *
 * @return  none
 *********************************************************************/
static void ota_confirm_boot(void)
{
	OTADataFlashInfo_t info;
	EEPROM_READ(OTA_DATAFLASH_ADD, (uint32_t *)&info, sizeof(info));

	if (info.BootOK == BOOT_MARK_CONFIRMED) {
		return; // already confirmed, nothing to do
	}

	uint8_t r_st, e_st, w_st;
	uint8_t block_buf[16];

	r_st = EEPROM_READ(OTA_DATAFLASH_ADD, (uint32_t *)&block_buf[0], 4);
	e_st = EEPROM_ERASE(OTA_DATAFLASH_ADD, EEPROM_PAGE_SIZE);

	info.BootOK      = BOOT_MARK_CONFIRMED;
	info.BootPending = BOOT_MARK_UNCONFIRMED; // clear pending flag too

	tmos_memcpy(block_buf, &info, sizeof(info));
	w_st = EEPROM_WRITE(OTA_DATAFLASH_ADD, (uint32_t *)&block_buf[0], 4);

	PRINT("ota_confirm_boot: flag=%02x ok=%02x r=%02x e=%02x w=%02x\n",
		info.ImageFlag, info.BootOK, r_st, e_st, w_st);
}
#endif // OTA_ENABLED

#define NEXT_STATE(v, min, max) \
				(v)++; \
				if ((v) >= (max)) \
					(v) = (min)

enum MODES {
	MENU = 0,
	NORMAL,
	DOWNLOAD,
	CLOCK,
	GAME,
	POWER_OFF,
	MODES_COUNT,
};

static int menu_cursor=0;
#define MENU_ITEMS_COUNT 5
static const char *menu_labels[] = {
	"ANIMATION",
	"BT-PAIRING",
	"CLOCK MODE",
	"GAMES",
	"OFF"
};
#define MENU_IDX_ANIMATION 0
#define MENU_IDX_BLE       1
#define MENU_IDX_CLOCK     2
#define MENU_IDX_GAMES     3
#define MENU_IDX_OFF       4

#define ANI_BASE_SPEED_T      (200000) // uS
#define ANI_MARQUE_SPEED_T    (100000) // uS
#define ANI_FLASH_SPEED_T     (500000) // uS
#define SCAN_BOOTLD_BTN_SPEED_T         (200000) // uS
#define ANI_SPEED_STRATEGY(speed_level) \
				(ANI_BASE_SPEED_T - ((speed_level) \
				* ANI_BASE_SPEED_T / 8))

#define ANI_NEXT_STEP       (1 << 0)
#define ANI_MARQUE          (1 << 1)
#define ANI_FLASH           (1 << 2)
#define SCAN_BOOTLD_BTN     (1 << 3)
#define BLE_NEXT_STEP       (1 << 4)
#define CLOCK_TICK          (1 << 5)
#define STOPWATCH_TICK  	(1 << 6)
#define BLE_OFF_DONE 		(1 << 7)

typedef enum {
	SW_STOPPED,
	SW_RUNNING,
} sw_state_t;

static sw_state_t sw_state = SW_STOPPED;
static uint32_t sw_centiseconds = 0;

static tmosTaskID common_taskid = INVALID_TASK_ID ;

// Set when power-off waits for the boot key to be released
static uint8_t poweroff_pending;

volatile uint16_t fb[LED_COLS] = {0};
volatile int mode, is_play_sequentially = 1;
static int clock_active = 0;

__HIGH_CODE

static void mode_setup_normal();
/* ---- entering the bootloader on a command from USB ----------------------
 * Sending the text "wch-ispT" over the USB serial port (or as a HID report)
 * starts the chip's bootloader, like holding KEY2 does, so the badge can be
 * flashed without touching it.
 *
 * A restart is no use: the real bootloader only stays if the boot pin PB22
 * is physically held. So the bootloader's RAM image is loaded here from the
 * chip's own flash, the way its own start-up code would, its three "is the pin held?"
 * routines are replaced by one that says yes, and its main routine is
 * entered with a plain jump.
 *
 * The app runs without the right to touch the processor's control registers:
 * a csr instruction faults, and the fault handler restarts the chip. Nothing
 * on this path may use one. Interrupts are switched off through the
 * interrupt controller instead.
 *
 * Once started, nothing the copy needs may live in flash: the bootloader
 * erases and rewrites it, and a hook into the old firmware's code would
 * land in the new firmware's (this hung the badge once).
 */
static volatile uint8_t isp_request;

static volatile uint8_t cal_request;
static uint8_t cal_args[18];

static void usb_rx(uint8_t *buf, uint16_t len)
{
	if (len >= 4 && memcmp(buf, "reel", 4) == 0) {      /* see show_next() in life.c */
		extern volatile uint8_t show_pick[16], show_picks;
		int n = len - 4 > 16 ? 16 : (int)len - 4;
		show_picks = 0;
		for (int i = 0; i < n; i++)
			show_pick[i] = buf[4 + i];
		show_picks = (uint8_t)n;
		return;
	}
	if (len >= 6 && memcmp(buf, "blvl", 4) == 0) {      /* see black_frame() in life.c */
		extern volatile uint8_t black_level, black_work;
		black_level = buf[4];
		black_work = buf[5];
		return;
	}
	if (len >= 4 && memcmp(buf, "hang", 4) == 0) {      /* to try the watchdog: see wdog_arm() in life.c */
		extern volatile uint8_t hang_request;
		hang_request = 1;
		return;
	}
	if (len >= 4 && memcmp(buf, "strm", 4) == 0) {      /* see frame_out() in life.c */
		extern volatile uint8_t stream_every;
		stream_every = len > 4 ? buf[4] : 0;
		return;
	}
	if (len >= 4 && memcmp(buf, "gdmp", 4) == 0) {      /* see gray_dump() in life.c */
		extern volatile uint8_t gray_dump_request;
		gray_dump_request = 1;
		return;
	}
	if (len >= 8 && memcmp(buf, "gpix", 4) == 0) {      /* see gray_fill() in life.c */
		memcpy(cal_args, buf + 4, 4);
		cal_request = 2;
		return;
	}
	if (len >= 22 && memcmp(buf, "gcal", 4) == 0) {     /* see gray_cal() in life.c */
		memcpy(cal_args, buf + 4, sizeof(cal_args));
		cal_request = 1;
		return;
	}
	if (len >= 8 && memcmp(buf, "wch-isp", 7) == 0) {
		isp_request = buf[7];
		return;
	}
	legacy_usb_rx(buf, len);
}

/* The bootloader sits in the chip's own flash at 0x78000. Its start-up code
 * copies 0x2418 bytes from 0xa4 behind that to 0x20003800 and clears what
 * follows up to 0x200060c0; the same is done here. Only version 02.40 for
 * the CH582 is known: anything else is left alone. */
#define ISP_IMAGE     ((const uint8_t *)(0x78000 + 0xa4))
#define ISP_IMAGE_LEN 0x2418
#define ISP_RAM       0x20003800

static int isp_known(void)
{
	static const uint8_t pin_check[8] = { 0xb7, 0x17, 0x00, 0x40, 0x03, 0xa5, 0x47, 0x0c };
	static const uint8_t main_start[8] = { 0x39, 0x71, 0x22, 0xdc, 0x23, 0x82, 0x01, 0xc4 };
	return memcmp(ISP_IMAGE + (0x20003890 - ISP_RAM), pin_check, 8) == 0
	    && memcmp(ISP_IMAGE + (0x200038a2 - ISP_RAM), pin_check, 8) == 0
	    && memcmp(ISP_IMAGE + (0x200038b0 - ISP_RAM), pin_check, 8) == 0
	    && memcmp(ISP_IMAGE + (0x20004ebc - ISP_RAM), main_start, 8) == 0;
}

__attribute__((noreturn, noinline)) static void isp_load(void)
{
	/* From here on the app's own memory is overwritten: only locals. */
	volatile uint8_t *ram = (volatile uint8_t *)0x20003800;
	for (uint32_t i = 0; i < ISP_IMAGE_LEN; i++)
		ram[i] = ISP_IMAGE[i];
	for (uint32_t i = 0x2418; i < 0x28c0; i++)
		ram[i] = 0;
	/* "li a0,1 ; ret" over each of the three pin routines. Nothing the
	 * copy uses may live in flash: the bootloader is about to erase it. */
	static const uint16_t yes[2] = { 0x4505, 0x8082 };
	volatile uint16_t *pin;
	uint16_t y0 = yes[0], y1 = yes[1];
	pin = (volatile uint16_t *)0x20003890; pin[0] = y0; pin[1] = y1;   /* PB7?  */
	pin = (volatile uint16_t *)0x200038a2; pin[0] = y0; pin[1] = y1;   /* PB11? */
	pin = (volatile uint16_t *)0x200038b0; pin[0] = y0; pin[1] = y1;   /* PB22  */
	asm volatile(
		".option push\n .option norelax\n"
		"li gp,0x20006410\n li sp,0x20008000\n"
		"li t0,0x20004ebc\n jr t0\n"
		".option pop\n");
	while (1)
		;
}

static void enter_isp(uint8_t method)
{
	if (method != 'T' || !isp_known())
		return;
	wdog_arm(0);                           /* the bootloader knows nothing of it */
	for (int n = 16; n < 64; n++)
		PFIC_DisableIRQ(n);
	leds_releaseall();
	/* Leave the USB bus and stay off it long enough for the computer to
	 * notice, so that it asks the bootloader who it is. (DelayMs runs
	 * about three times fast here.) */
	R8_USB_INT_EN = 0;
	R8_USB_CTRL = RB_UC_RESET_SIE | RB_UC_CLR_ALL;
	R8_UDEV_CTRL = 0;
	R16_PIN_ANALOG_IE &= ~(RB_PIN_USB_IE | RB_PIN_USB_DP_PU);
	DelayMs(2000);
	isp_load();
}

static void disp_clock();
static void disp_menu();
static void menu_up();
static void menu_down();
static void enter_clock_submenu();
static void disp_stopwatch();
void return_to_menu();
static void enter_games_submenu(void);
static void enter_security_submenu();
static void bt_pairing_bypass();

__HIGH_CODE
static void bm_transition()
{
	if (is_play_sequentially) {
		is_play_sequentially = 0;
		bmlist_gohead();
		return;
	}

	bmlist_current()->anim_step = 0;
	bmlist_gonext();
	if (bmlist_current() == bmlist_head()) {
		is_play_sequentially = 1;
		return;
	}
}
void play_splash(xbm_t *xbm, int col, int row, int spT)
{
	while (ani_xbm_scrollup_pad(xbm, 11, 11, 11, fb, 0, 0) != 0) {
		DelayMs(spT);
	}
}

// Shown when no stored bitmap can be loaded. Static, so it is always there.
static uint16_t blank_cols[LED_COLS];

void load_bmlist()
{
	data_legacy_t header;
	data_get_header(&header);
	if (memcmp(header.header, "wang", 5))
		return; // no bitmap stored in flash

	bm_t *curr_bm = bmlist_current();
	int loaded = 0;

	// Give the memory of the current bitmap back before loading. Otherwise a
	// bitmap that fits on its own does not fit next to the one it replaces.
	// Nothing reads the list while this function runs.
	if (curr_bm->buf != blank_cols)
		free(curr_bm->buf);
	curr_bm->buf = NULL;

	for (int i=0; i<8; i++) {
		bm_t *bm = flash2newbm(i);
		if (bm == NULL)
			continue;
		bmlist_append(bm);
		loaded++;
	}

	if (!loaded) {
		// Nothing stored, or nothing that fits in RAM. Keep the current
		// entry with a blank bitmap, so that the list never becomes empty.
		curr_bm->buf = blank_cols;
		curr_bm->width = LED_COLS;
		curr_bm->modes = 0;
		curr_bm->is_flash = 0;
		curr_bm->is_marquee = 0;
		curr_bm->anim_step = 0;
		return;
	}
	bmlist_gonext();

	bmlist_drop(curr_bm); // its buffer is already released
}

static uint16_t common_tasks(tmosTaskID task_id, uint16_t events)
{
	static int marque_step, flash_step;

	if(events & SYS_EVENT_MSG) {
		uint8 *pMsg = tmos_msg_receive(common_taskid);
		if(pMsg != NULL)
		{
			tmos_msg_deallocate(pMsg);
		}
		return (events ^ SYS_EVENT_MSG);
	}

	if(events & ANI_NEXT_STEP) {

		static int (*animations[])(bm_t *bm, uint16_t *fb) = {
			ani_scroll_left,
			ani_scroll_right,
			ani_scroll_up,
			ani_scroll_down,
			ani_fixed,
			ani_animation,
			ani_snowflake,
			ani_picture,
			ani_laser
		};

		bm_t *bm = bmlist_current();
		if (animations[LEGACY_GET_ANIMATION(bm->modes)])
			if (animations[LEGACY_GET_ANIMATION(bm->modes)](bm, fb) == 0
				&& is_play_sequentially) {
				bm->anim_step = 0;
				bmlist_gonext();
			}
		if (bm->is_flash) {
			ani_flash(bm, fb, flash_step);
		}
		if (bm->is_marquee) {
			ani_marque(bm, fb, marque_step);
		}

		uint32_t t = ANI_SPEED_STRATEGY(LEGACY_GET_SPEED(bm->modes));
		tmos_start_task(common_taskid, ANI_NEXT_STEP, t / 625);

		return events ^ ANI_NEXT_STEP;
	}

	if (events & ANI_MARQUE) {
		bm_t *bm = bmlist_current();
		marque_step++;
		if (bm->is_marquee) {
			ani_marque(bm, fb, marque_step);
		}

		return events ^ ANI_MARQUE;
	}

	if (events & SCAN_BOOTLD_BTN) {
		static uint32_t hold;
		if (cal_request) {
			if (cal_request == 2) gray_fill(cal_args); else gray_cal(cal_args);
			cal_request = 0;
		}
		if (isp_request) {
			uint8_t m = isp_request;
			isp_request = 0;
			enter_isp(m);
		}
		hold = isBootKeyPressed() ? hold + 1 : 0;
		if (hold > 10) {
			wdog_arm(0);
			reset_jump();
		}
		if (poweroff_pending && hold == 0) {
			poweroff();
		}

		return events ^ SCAN_BOOTLD_BTN;
	}

	if (events & ANI_FLASH) {
		bm_t *bm = bmlist_current();
		flash_step++;

		if (bm->is_flash) {
			ani_flash(bm, fb, flash_step);
		}
		if (bm->is_marquee) {
			ani_marque(bm, fb, marque_step);
		}

		return events ^ ANI_FLASH;
	}

	if (events & BLE_NEXT_STEP) {
		ani_xbm_next_frame(&bluetooth, fb, 10, 0);

		return events ^ BLE_NEXT_STEP;
	}

	if (events & CLOCK_TICK) {
		disp_clock();
		return events ^ CLOCK_TICK;
	}

	if (events & STOPWATCH_TICK) {
		sw_centiseconds++;
		disp_stopwatch();
		return events ^ STOPWATCH_TICK;
	}

	if (events & BLE_OFF_DONE) {
		ble_disable_advertise();
		return_to_menu();
		return events ^ BLE_OFF_DONE;
	}

	return 0;
}

void ble_setup()
{
	ble_hardwareInit();
	tmos_clockInit();

	peripheral_init();

	if (! badge_cfg.ble_always_on) {
		ble_disable_advertise();
	}

	devInfo_registerService();
	legacy_registerService();
	batt_registerService();
	ng_registerService();
}

static void spawn_tasks()
{
	common_taskid = TMOS_ProcessEventRegister(common_tasks);

	tmos_start_reload_task(common_taskid, ANI_MARQUE, ANI_MARQUE_SPEED_T / 625);
	tmos_start_reload_task(common_taskid, ANI_FLASH, ANI_FLASH_SPEED_T / 625);
	tmos_start_reload_task(common_taskid, SCAN_BOOTLD_BTN,
				SCAN_BOOTLD_BTN_SPEED_T / 625);
	tmos_start_task(common_taskid, ANI_NEXT_STEP, 500000 / 625);
}

static void start_ble_animation()
{
	tmos_stop_task(common_taskid, ANI_NEXT_STEP);
	tmos_stop_task(common_taskid, ANI_MARQUE);
	tmos_stop_task(common_taskid, ANI_FLASH);
	memset(fb, 0, sizeof(fb));

	tmos_start_reload_task(common_taskid, BLE_NEXT_STEP, 500000 / 625);
}

static void start_normal_animation()
{
	tmos_start_reload_task(common_taskid, ANI_MARQUE, ANI_MARQUE_SPEED_T / 625);
	tmos_start_reload_task(common_taskid, ANI_FLASH, ANI_FLASH_SPEED_T / 625);
	tmos_start_task(common_taskid, ANI_NEXT_STEP, 500000 / 625);
	tmos_stop_task(common_taskid, BLE_NEXT_STEP);
}

static void resume_from_streaming()
{
	if (badge_cfg.ble_always_on) {
		start_normal_animation();
	} else {
		start_ble_animation();
	}
}

static void stop_all_animation()
{
	tmos_stop_task(common_taskid, ANI_NEXT_STEP);
	tmos_stop_task(common_taskid, ANI_MARQUE);
	tmos_stop_task(common_taskid, ANI_FLASH);
	tmos_stop_task(common_taskid, BLE_NEXT_STEP);
	memset(fb, 0, sizeof(fb));
}

int streaming_enabled;

uint8_t streaming_setting(uint8_t *params, uint16_t len)
{
	if (params[0] == 0x00) { // enter streaming mode
		stop_all_animation();
		streaming_enabled = 1;
	} else if (params[0] == 0x01) { // return to normal mode
		resume_from_streaming();
		streaming_enabled = 0;
	}
	return 0;
}

uint8_t stream_bitmap(uint8_t *params, uint16_t len)
{
	if (! streaming_enabled) {
		return -1;
	}

	tmos_memcpy(fb, params, min(LED_COLS * 2, len));
	return 0;
}

static void debug_init()
{
	GPIOA_SetBits(GPIO_Pin_9);
	GPIOA_ModeCfg(GPIO_Pin_8, GPIO_ModeIN_PU);
	GPIOA_ModeCfg(GPIO_Pin_9, GPIO_ModeOut_PP_5mA);
	UART1_DefInit();
	UART1_BaudRateCfg(921600);
}

static void disp_bat_stt(int bat_percent, int col, int row)
{
	if (bat_percent < 0) {
		xbm2fb(&batwarn_xbm, fb, col, row);
		return;
	}

	xbm2fb(&bat_xbm, fb, col, row);
	bat_percent /= 10;
	for (int i=1; i <= bat_percent; i++) {
		fb[col + i] = fb[col];
	}
}

static void fb_putchar(char c, int col, int row)
{
	for (int i=0; i < 6; i++) {
		if (col + i >= LED_COLS) break;
		fb[col + i] = (fb[col + i] & ~(0x7f << row))
				| (font5x7[c - ' '][i] << row);
	}
}

static void fb_puts(char *s, int len, int col, int row)
{
	while (*s && len--) {
		fb_putchar(*s, col, row);
		col += 6;
		s++;
	}
}

static void fb_putchar_small(char c, int col, int row)
{
	for (int i = 0; i < 4; i++) {
		if (col + i >= LED_COLS) break;
		fb[col + i] = (fb[col + i] & ~(0x1f << row)) | (font3x5[c - ' '][i] << row);
	}
}

static void fb_puts_small(char *s, int len, int col, int row)
{
	while (*s && len--) {
		fb_putchar_small(*s, col, row);
		col += 4;
		s++;
	}
}

static void disp_auth_code(uint16_t code)
{
	memset(fb, 0, sizeof(fb));
	char buf[5];
	buf[0] = '0' + (code / 1000) % 10;
	buf[1] = '0' + (code / 100)  % 10;
	buf[2] = '0' + (code / 10)   % 10;
	buf[3] = '0' + (code)        % 10;
	buf[4] = '\0';
	fb_puts(buf, 4, 8, 2);   // centered on 44-col display, row 2
}

#ifdef OTA_ENABLED
void disp_ota_progress(uint8_t percent)
{
	if (!ota_display_active) {
		stop_all_animation();
		ota_display_active = 1;
	}
	if (percent > 100) percent = 100;

	memset((void *)fb, 0, sizeof(fb));
	fb_puts_small("UPDATING", 8, 6, 0);

	char buf[5];
	int len = 0;
	if (percent >= 100) { buf[len++]='1'; buf[len++]='0'; buf[len++]='0'; }
	else if (percent >= 10) { buf[len++]='0'+(percent/10); buf[len++]='0'+(percent%10); }
	else { buf[len++]='0'+percent; }
	buf[len++] = '%'; buf[len] = '\0';
	fb_puts_small(buf, len, (LED_COLS - len * 4) / 2, 6);
}

void disp_ota_cancel(void)
{
	if (!ota_display_active) return;
	ota_display_active = 0;
	return_to_menu();
}
#endif // OTA_ENABLED

static void disp_clock()
{
	uint16_t year, month, day, hour, minute, second;
	RTC_GetTime(&year, &month, &day, &hour, &minute, &second);
	memset(fb, 0, sizeof(fb));

	char buf[6];
	buf[0] = '0' + hour / 10;
	buf[1] = '0' + hour % 10;
	buf[2] = ':';
	buf[3] = '0' + minute / 10;
	buf[4] = '0' + minute % 10;
	buf[5] = '\0';

	fb_puts(buf, 5, 2, 2);
}

static void disp_menu()
{
	memset(fb, 0, sizeof(fb));

	int page = menu_cursor / 2;
	int item0 = page * 2;
	int item1 = page * 2 + 1;

	// top item
	if (menu_cursor == item0)
		fb_putchar_small('>', 0, 0);
	fb_puts_small((char *)menu_labels[item0],
				  strlen(menu_labels[item0]), 4, 0);

	// bottom item
	if (item1 < MENU_ITEMS_COUNT) {
		if (menu_cursor == item1)
			fb_putchar_small('>', 0, 6);
		fb_puts_small((char *)menu_labels[item1],
					  strlen(menu_labels[item1]), 4, 6);
	}
}

static void menu_up(){
	menu_cursor--;
	if (menu_cursor < 0) menu_cursor = MENU_ITEMS_COUNT - 1;
	disp_menu();
}

static void menu_down(){
	menu_cursor++;
	if(menu_cursor > MENU_ITEMS_COUNT - 1) menu_cursor = 0;
	disp_menu();
}

static void menu_select(){
	switch (menu_cursor) {
		case MENU_IDX_ANIMATION:
			mode = NORMAL;
			btn_onOnePress(KEY1, NULL);
			btn_onOnePress(KEY2, bm_transition);
			mode_setup_normal();
			break;
		case MENU_IDX_BLE:
			mode = DOWNLOAD;
			btn_onOnePress(KEY2, NULL);
			btn_onLongPress(KEY1, NULL);
			btn_onLongPress(KEY2, return_to_menu);
			if (badge_cfg.ble_security) {
				uint16_t auth_code = tmos_rand() % 10000;
				legacy_set_auth_code(auth_code);
				ble_enable_advertise();
		#if HW_KEY_COUNT == 4
				auxbtn_onOnePress(KEY4, bt_pairing_bypass);
		#else
				btn_onLongPress(KEY1, bt_pairing_bypass);
		#endif
				disp_auth_code(auth_code);
			} else {
				ble_enable_advertise();
				start_ble_animation();
		#if HW_KEY_COUNT == 4
				auxbtn_onOnePress(KEY4, return_to_menu);
		#else
				btn_onLongPress(KEY1, return_to_menu);
		#endif
			}
			break;
		case MENU_IDX_CLOCK:
			enter_clock_submenu();
			break;
		case MENU_IDX_GAMES:
			enter_games_submenu();
			break;
		/*case MENU_IDX_SECURITY:
			enter_security_submenu();
			break; */
		case MENU_IDX_OFF:
			mode = POWER_OFF;
			// When OFF is selected with the boot key, wait for its release:
			// a longer hold enters the bootloader instead.
			if (isBootKeyPressed())
				poweroff_pending = 1;
			else
				poweroff();
			break;
	}
}

static void disp_stopwatch()
{
	uint32_t cs = sw_centiseconds;
	uint32_t minutes = cs / 6000;
	uint32_t seconds = (cs % 6000) / 100;
	uint32_t centis  = cs % 100;

	char buf[8];
	buf[0] = '0' + minutes % 10;  // M:SS:cs - to be able to fit it on the badge at the usual font size 5x7
	buf[1] = ':';
	buf[2] = '0' + seconds / 10;
	buf[3] = '0' + seconds % 10;
	buf[4] = ':';
	buf[5] = '0' + centis / 10;
	buf[6] = '0' + centis % 10;
	buf[7] = '\0';

	memset(fb, 0, sizeof(fb));
	fb_puts(buf, 7, 2, 2);
}

static void sw_startstop()
{
	if (sw_state == SW_STOPPED) {
		sw_state = SW_RUNNING;
		tmos_start_reload_task(common_taskid, STOPWATCH_TICK, 10000 / 625);
	} else {
		sw_state = SW_STOPPED;
		tmos_stop_task(common_taskid, STOPWATCH_TICK);
	}
}

static void sw_reset()
{
	sw_centiseconds = 0;
	disp_stopwatch();
}

static void sw_back()
{
	sw_state = SW_STOPPED;
	tmos_stop_task(common_taskid, STOPWATCH_TICK);
	enter_clock_submenu();
}

// Clock submenu: 0 = Time, 1 = Stopwatch
static int clock_submenu_sel = 0;

static void disp_clock_submenu()
{
	memset(fb, 0, sizeof(fb));
	if (clock_submenu_sel == 0)
		fb_putchar_small('>', 0, 0);
	else
		fb_putchar_small('>', 0, 6);

	fb_puts_small("TIME", 4, 4, 0);
	fb_puts_small("STOPWATCH", 9, 4, 6);
}

static void clock_submenu_nav()
{
	clock_submenu_sel ^= 1;
	disp_clock_submenu();
}

static void clock_submenu_select()
{
	if (clock_submenu_sel == 0) {
		// Enter Time mode
		clock_active = 1;
		tmos_start_reload_task(common_taskid, CLOCK_TICK, 1000000 / 625);
		btn_onOnePress(KEY1, NULL);
		btn_onOnePress(KEY2, NULL);
		btn_onLongPress(KEY1, NULL);
		btn_onLongPress(KEY2, enter_clock_submenu);
	} else {
		// Enter Stopwatch mode
		sw_state = SW_STOPPED;
		sw_centiseconds = 0;
		disp_stopwatch();
		btn_onOnePress(KEY1, sw_startstop);
		btn_onOnePress(KEY2, sw_reset);
		btn_onLongPress(KEY1, NULL);
		btn_onLongPress(KEY2, sw_back);
	}
}

static int security_submenu_sel = 0;  // 0 = ENABLE, 1 = DISABLE

static void disp_security_submenu()
{
	memset(fb, 0, sizeof(fb));
	if (security_submenu_sel == 0)
		fb_putchar_small('>', 0, 0);
	else
		fb_putchar_small('>', 0, 6);

	fb_puts_small("ENABLE", 6, 4, 0);
	fb_puts_small("DISABLE", 7, 4, 6);
}

static void security_submenu_nav()
{
	security_submenu_sel ^= 1;
	disp_security_submenu();
}

static void security_submenu_select()
{
	badge_cfg.ble_security = (security_submenu_sel == 0) ? 1 : 0;
	cfg_writeflash_def(&badge_cfg);
	return_to_menu();
}

static void bt_pairing_bypass()
{
	legacy_bypass_auth();       // skip auth for this session
#if HW_KEY_COUNT == 4
	auxbtn_onOnePress(KEY4, return_to_menu);  // restore KEY4 to normal
#else
	btn_onLongPress(KEY1, return_to_menu);    // restore KEY1 long-press to normal
#endif
	start_ble_animation();      // drop PIN display, show BT animation
}

static void enter_security_submenu()
{
	stop_all_animation();
	// cursor starts on current state
	security_submenu_sel = badge_cfg.ble_security ? 0 : 1;
	btn_onOnePress(KEY1, security_submenu_nav);   // navigate up/down
	btn_onOnePress(KEY2, security_submenu_nav);   // navigate up/down
#if HW_KEY_COUNT == 4
	auxbtn_onOnePress(KEY3, security_submenu_select);  // confirm
	auxbtn_onOnePress(KEY4, return_to_menu);           // cancel
#else
	btn_onLongPress(KEY1, security_submenu_select);    // confirm
	btn_onLongPress(KEY2, return_to_menu);              // cancel
#endif
	disp_security_submenu();
}

static void enter_clock_submenu()
{
	clock_active = 0;
	tmos_stop_task(common_taskid, CLOCK_TICK);
	stop_all_animation();
	clock_submenu_sel = 0;

	btn_onOnePress(KEY1, clock_submenu_nav);
	btn_onOnePress(KEY2, clock_submenu_nav);
#if HW_KEY_COUNT == 4
	btn_onLongPress(KEY1, NULL);
	btn_onLongPress(KEY2, NULL);
	auxbtn_onOnePress(KEY3, clock_submenu_select);
	auxbtn_onOnePress(KEY4, return_to_menu);
#else
	btn_onLongPress(KEY1, clock_submenu_select);
	btn_onLongPress(KEY2, return_to_menu);
#endif

	disp_clock_submenu();
}

// Games submenu: 0 = Snake, 1 = Flappy, 2 = Pong
#define GAMES_COUNT 17
static int games_submenu_sel = 0;

static void disp_games_submenu(void)
{
	memset(fb, 0, sizeof(fb));
	static const char *labels[] = { "SNAKE", "FLAPPY", "PONG", "LIFE", "MARCH", "ROAD", "ROTO", "CAL", "SWARM", "GASKET", "SPONGE", "SHIP", "SKIM", "BULB", "SHOW", "MANDEL", "FLUID" };

	int page  = games_submenu_sel / 2;
	int item0 = page * 2;
	int item1 = page * 2 + 1;

	if (games_submenu_sel == item0)
		fb_putchar_small('>', 0, 0);
	fb_puts_small((char *)labels[item0], strlen(labels[item0]), 4, 0);

	if (item1 < GAMES_COUNT) {
		if (games_submenu_sel == item1)
			fb_putchar_small('>', 0, 6);
		fb_puts_small((char *)labels[item1], strlen(labels[item1]), 4, 6);
	}
}

static void games_submenu_nav(void)
{
	games_submenu_sel = (games_submenu_sel + 1) % GAMES_COUNT;
	disp_games_submenu();
}

static void games_submenu_select(void)
{
	mode = GAME;
	stop_all_animation();
	switch (games_submenu_sel) {
		case 0:
			game_start((uint16_t *)fb);
			break;
		case 1:
			flappy_start((uint16_t *)fb);
			break;
		case 2:
			pong_start((uint16_t *)fb);
			break;
		case 3:
			life_start((uint16_t *)fb);
			break;
		case 4:
			march_start();
			break;
		case 5:
			road_start();
			break;
		case 6:
			roto_start();
			break;
		case 7:
			cal_start();
			break;
		case 8:
			swarm_start();
			break;
		case 9:
			gasket_start();
			break;
		case 10:
			sponge_start();
			break;
		case 11:
			ship_start();
			break;
		case 12:
			skim_start();
			break;
		case 13:
			bulb_start();
			break;
		case 14:
			show_start();
			break;
		case 15:
			mandel_start();
			break;
		case 16:
			fluid_start();
			break;
	}
}

static void enter_games_submenu(void)
{
	games_submenu_sel = 0;
	stop_all_animation();

	btn_onOnePress(KEY1, games_submenu_nav);
	btn_onOnePress(KEY2, games_submenu_nav);
#if HW_KEY_COUNT == 4
	auxbtn_onOnePress(KEY3, games_submenu_select);
	auxbtn_onOnePress(KEY4, return_to_menu);
#else
	btn_onLongPress(KEY1, games_submenu_select);
	btn_onLongPress(KEY2, return_to_menu);
#endif

	disp_games_submenu();
}

void return_to_menu()
{
	show_stop();
	stop_all_animation();
	tmos_stop_task(common_taskid, CLOCK_TICK);
	tmos_stop_task(common_taskid, STOPWATCH_TICK);
	sw_state = SW_STOPPED;
	clock_active = 0;

	mode = MENU;
	btn_onOnePress(KEY1, menu_up);
	btn_onOnePress(KEY2, menu_down);
#if HW_KEY_COUNT == 4
	btn_onLongPress(KEY1, NULL);
	btn_onLongPress(KEY2, NULL);
	auxbtn_onOnePress(KEY3, menu_select);
	auxbtn_onOnePress(KEY4, return_to_menu);
#else
	btn_onLongPress(KEY1, menu_select);
	btn_onLongPress(KEY2, NULL);
#endif
	disp_menu();
}

static void disp_charging()
{
	int blink = 0;
	uint32_t elapsed_ms = 0;

	while (1) {
		btn_tick();
		int percent = batt_raw2percent(batt_raw());

#ifdef OTA_ENABLED
		if (!ota_confirmed && elapsed_ms >= OTA_BOOT_CONFIRM_TIMEOUT_MS) {
			ota_confirm_boot();
			ota_confirmed = 1;
		}
#endif

		if (charging_status()) {
			disp_bat_stt(blink ? percent : 0, 2, 2);
			if (ani_xbm_next_frame(&fabm_xbm, fb, 16, 0) == 0) {
				fb_puts(VERSION_ABBR, sizeof(VERSION_ABBR), 16, 2);
				fb_putchar(' ', 40, 2);
			}
			blink = !blink;
			DelayMs(500);
			elapsed_ms += 500;
		} else {
			disp_bat_stt(percent, 7, 2);
			DelayMs(500);
			elapsed_ms += 500;
			return;
		}
	}
}

void clean_bmlist()
{
	bm_t *curr_bm = bmlist_current();
	while (curr_bm->next != curr_bm)
		bmlist_drop(curr_bm->next);
}

void reload_bmlist()
{
	clean_bmlist();
	load_bmlist();
}

static void mode_setup_normal()
{
	btn_onOnePress(KEY2, bm_transition);
	btn_onLongPress(KEY1, NULL);
	btn_onLongPress(KEY2, return_to_menu);
	reload_bmlist();
	start_normal_animation();
}

static void disp_ble_off()
{
	memset(fb, 0, sizeof(fb));
	fb_puts_small("BLUETOOTH", 9, 4, 0);
	fb_puts_small("OFF", 3, 4, 6);
}

void handle_after_rx()
{
	if (badge_cfg.reset_rx) {
		SYS_ResetExecute();
	} else {
		tmos_stop_task(common_taskid, CLOCK_TICK);
		tmos_stop_task(common_taskid, STOPWATCH_TICK);
		sw_state = SW_STOPPED;
		clock_active = 0;
		stop_all_animation();
		disp_ble_off();
		tmos_start_task(common_taskid, BLE_OFF_DONE, 1500000 / 625);
	}
}

int main()
{
	mem_paint();                           /* for measuring how much stack gets used: see life.c */
#ifdef OTA_ENABLED
	ReadImageFlag();
#endif
	SetSysClock(CLK_SOURCE_PLL_60MHz);
	debug_init();
	PRINT("\nDebug console is on UART%d\n", DEBUG);

	cdc_onWrite(usb_rx);
	hiddev_onWrite(usb_rx);
	usb_start();

	/* Make sure the boot pin is an input: a restart without a chip reset
	 * keeps whatever the pin was set to before. */
	GPIOB_ModeCfg(KEY2_PIN, GPIO_ModeIN_PU);
	led_init();
	TMR0_TimerInit((FREQ_SYS / 2000) / 2);
	TMR0_ITCfg(ENABLE, TMR0_3_IT_CYC_END);
	PFIC_EnableIRQ(TMR0_IRQn);

	bmlist_init(LED_COLS * 4);

	btn_init();
	btn_onOnePress(KEY1, menu_up);
	btn_onOnePress(KEY2, menu_down);
	btn_onLongPress(KEY1, menu_select);

#if HW_KEY_COUNT == 4
	auxbtn_init();
	auxbtn_onOnePress(KEY3, menu_select);
	auxbtn_onOnePress(KEY4, return_to_menu);
#endif

	power_init();
	/* The charging screen (battery + logo, repeating for as long as the
	 * battery charges) is skipped, so the badge also starts while on USB. */
	(void)disp_charging;
#ifdef OTA_ENABLED
	if (!ota_confirmed) {
		ota_confirm_boot();
		ota_confirmed = 1;
	}
#endif
	cfg_init();
	xbm_t spl = {
		.bits = &(badge_cfg.splash_bm_bits),
		.w = badge_cfg.splash_bm_w,
		.h = badge_cfg.splash_bm_h,
		.fh = badge_cfg.splash_bm_fh,
	};
	/* Show which build this is (the time it was built) for a second. */
	memset(fb, 0, sizeof(fb));
	fb_puts(BUILD_STAMP, sizeof(BUILD_STAMP), 4, 2);
	DelayMs(1200);
	memset(fb, 0, sizeof(fb));             /* (the reel opens with three seconds of black: see life.c) */
	play_splash(&spl, 0, 0, badge_cfg.splash_speedT);

	load_bmlist();

	ble_setup();

	spawn_tasks();
	btn_init_task();
#if HW_KEY_COUNT == 4
	auxbtn_init_task();
#endif
	game_init();
	flappy_init();
	pong_init();
	life_init();
	march_init();
	road_init();
	roto_init();
	stop_all_animation();

	/* Boot straight into the reel of all effects. Long-press KEY2 there returns to the
	 * normal menu (ANIMATION, BT-PAIRING, CLOCK, GAMES, OFF). */
	mode = GAME;
	show_start();
	while (1) {
		WWDG_SetCounter(0);                /* still going round: see wdog_arm() in life.c */
		TMOS_SystemProcess();
	}
}

__INTERRUPT
__HIGH_CODE
void TMR0_IRQHandler(void)
{
	static int i;
	int state;

	if (TMR0_GetITFlag(TMR0_3_IT_CYC_END)) {
		/* Brightness in 256 steps per pixel. Each double column is lit
		 * eight times, for 1.5, 3, 6 ... 192 us (times the brightness
		 * setting), each time with the pixels whose brightness has that
		 * bit set. gray_publish() in life.c has worked out the port
		 * settings and the time for every period; here they are only
		 * applied. Every period runs from one register write (on) to
		 * another (off): short ones timed by a counted loop, long ones by
		 * restarting the timer and switching off first thing next time. */
		if (life_gray_active) {
			static uint8_t gk, gd, rested;
			uint32_t period = FREQ_SYS / 500000;        /* 2 us: go on at once */
			extern volatile uint32_t isr_count, isr_busy;
			isr_count++;

			R32_PA_DIR &= ~life_gray_mask[0];           /* all LEDs off */
			R32_PB_DIR &= ~life_gray_mask[1];

		next:
			if (++gk >= 8) {
				gk = 0;
				if (++gd >= LED_COLS / 2)
					gd = 0;
			}
			if (gk == 0 && gd == 0 && !rested) {
				/* Once per pass over the panel, rest for a while: that
				 * sets the refresh rate (about 140 a second) and leaves
				 * the processor to the drawing code. */
				rested = 1;
				gk = 7; gd = LED_COLS / 2 - 1;
				period = (FREQ_SYS / 1000000) * 3800;
			} else {
				rested = 0;
				uint32_t v = life_gray_it[gk][gd];
				if (v) {
					uint32_t it = v & 0x7fff;
					uint32_t da = life_gray_dir[gk][gd][0], db = life_gray_dir[gk][gd][1];
					R32_PA_OUT = (R32_PA_OUT & ~life_gray_mask[0]) | life_gray_out[gd][0];
					R32_PB_OUT = (R32_PB_OUT & ~life_gray_mask[1]) | life_gray_out[gd][1];
					R32_PA_PD_DRV = (R32_PA_PD_DRV & ~life_gray_mask[0]) | ((v & 0x8000) ? da : 0);
					R32_PB_PD_DRV = (R32_PB_PD_DRV & ~life_gray_mask[1]) | ((v & 0x8000) ? db : 0);
					R32_PA_DIR |= da;
					R32_PB_DIR |= db;                   /* LEDs on */
					if (it >= 450) {
						period = it * 4;                /* 4 clock cycles a pass */
					} else {
						uint32_t w = it > 3 ? it - 3 : 1;
						isr_busy += w;
						asm volatile("1: nop\n addi %0,%0,-1\n bnez %0,1b" : "+r"(w));
						R32_PA_DIR &= ~life_gray_mask[0];
						R32_PB_DIR &= ~life_gray_mask[1];
					}
				} else {
					goto next;                          /* nothing lit in this period: on to the next
					                                     * one now, without an interrupt for it */
				}
			}
			R32_TMR0_CNT_END = period;
			R8_TMR0_CTRL_MOD = RB_TMR_ALL_CLEAR;        /* restart the count */
			R8_TMR0_CTRL_MOD = RB_TMR_COUNT_EN;
			TMR0_ClearITFlag(TMR0_3_IT_CYC_END);
			return;
		}

		i++;
		state = i&3;

		if (state == 0) {
			if ((i >> 1) >= LED_COLS)
				i = 0;
			led_write2dcol(i >> 2, fb[i >> 1], fb[(i >> 1) + 1]);
		}
		else if (state > (badge_cfg.led_brightness&3))
			leds_releaseall();

		TMR0_ClearITFlag(TMR0_3_IT_CYC_END);
	}
}
