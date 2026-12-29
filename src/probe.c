/* Button-wiring diagnostic.
 *
 * Enables a pull-up on every safe GPIO, then streams the live level of all
 * pins over the USB serial port (/dev/ttyACM0) about ten times a second.
 * Pressing a button pulls its pin low, so its bit flips 1 -> 0 in the stream,
 * which reveals exactly which pin the button is on and that it is active-low.
 * (A button that instead drives its pin high would show 0 -> 1.)
 *
 * The USB pins (PB10/PB11) are left alone. Holding PB22 for ~2 s jumps to the
 * bootloader, as usual, so the badge can be reflashed without a capacitor short.
 */
#include <stdio.h>
#include <string.h>

#include "CH58x_common.h"
#include "usb/usb.h"
#include "button.h"
#include "power.h"

int main()
{
	int hold = 0;

	SetSysClock(CLK_SOURCE_PLL_60MHz);

	/* Pull-ups on all of port A, and all of port B except the two USB pins. */
	GPIOA_ModeCfg(0xFFFF, GPIO_ModeIN_PU);
	GPIOB_ModeCfg(~((1u << 10) | (1u << 11)) & 0x00FFFFFF, GPIO_ModeIN_PU);

	usb_start();

	uint32_t last_a = 0xFFFFFFFF, last_b = 0xFFFFFFFF;

	while (1) {
		DelayMs(80);

		uint32_t a = R32_PA_PIN & 0xFFFF;
		uint32_t b = R32_PB_PIN & 0x00FFFFFF;

		char msg[64];
		int n = snprintf(msg, sizeof(msg), "PA=%04lx PB=%06lx\n",
				(unsigned long)a, (unsigned long)b);
		cdc_tx_poll((uint8_t *)msg, n, 30);

		/* Also light a couple of LEDs-worth isn't possible here; the serial
		 * line is the readout. Track changes only to keep the loop simple. */
		(void)last_a; (void)last_b; last_a = a; last_b = b;

		hold = (!GPIOB_ReadPortPin(GPIO_Pin_22)) ? hold + 1 : 0;
		if (hold > 25)          /* ~2 s */
			reset_jump();
	}
}
