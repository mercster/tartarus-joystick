#include <linux/hid.h>
#include <linux/kernel.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/usb.h>
#include <linux/workqueue.h>

#define VENDOR_ID		0x1532
#define PRODUCT_ID		0x022b
#define KEYLIST_LEN		8
#define KBD_INUM		0x00
#define EXT_INUM		0x01
#define MOUSE_INUM		0x02
#define RZKEY_01		0x1E
#define RZKEY_02		0x1F
#define RZKEY_03		0x20
#define RZKEY_04		0x21
#define RZKEY_05		0x22
#define RZKEY_06		0x2B
#define RZKEY_07		0x14
#define RZKEY_08		0x1A
#define RZKEY_09		0x08
#define RZKEY_10		0x15
#define RZKEY_11		0x39
#define RZKEY_12		0x04
#define RZKEY_13		0x16
#define RZKEY_14		0x07
#define RZKEY_15		0x09
#define RZKEY_16		0x42
#define RZKEY_17		0x1D
#define RZKEY_18		0x1B
#define RZKEY_19		0x06
#define RZKEY_20		0x2C
#define RZKEY_CIRCLE	0x44
#define RZKEY_THMB_L	0x50
#define RZKEY_THMB_U	0x52
#define RZKEY_THMB_R	0x4F
#define RZKEY_THMB_D	0x51
#define MODKEY_SHIFT	0x02
#define MODKEY_ALT		0x04
#define MWHEEL_BTN		0x04

struct tartarus_gamepad;

struct drvdata {
	struct usb_device *parent;
	struct tartarus_gamepad *gamepad;
	u8 inum;
};

#define KEY_16_BUTTON		16
#define THUMB_BUTTON		21
#define WHEEL_CLICK_BUTTON	22
#define WHEEL_UP_BUTTON		23
#define WHEEL_DOWN_BUTTON	24
#define WHEEL_PULSE_MS		40

/* USB usages in physical button order, indexed by the one-based button number. */
static const u8 joystick_usages[] = {
	[1] = RZKEY_01, RZKEY_02, RZKEY_03, RZKEY_04, RZKEY_05,
	RZKEY_06, RZKEY_07, RZKEY_08, RZKEY_09, RZKEY_10,
	RZKEY_11, RZKEY_12, RZKEY_13, RZKEY_14, RZKEY_15,
	[KEY_16_BUTTON] = RZKEY_16, RZKEY_17, RZKEY_18, RZKEY_19, RZKEY_20,
	[THUMB_BUTTON] = RZKEY_CIRCLE,
};

static u16 joystick_button_code(unsigned int number)
{
	/* Match the kernel's HID Joystick button usage mapping. */
	if (number <= 16)
		return BTN_JOYSTICK + number - 1;

	return BTN_TRIGGER_HAPPY1 + number - 17;
}

struct tartarus_gamepad {
	struct list_head devices;
	struct usb_device *usb;
	struct input_dev *input;
	unsigned int interfaces;
	char phys[64];

	/* Both HID interfaces and the wheel work may report concurrently. */
	spinlock_t lock;
	struct delayed_work wheel_work;
	DECLARE_KFIFO(wheel_queue, u16, 32);
	u16 wheel_button;
	bool wheel_active;
};

static LIST_HEAD(gamepad_devices);
static DEFINE_MUTEX(gamepad_devices_lock);

static void gamepad_wheel_press(struct tartarus_gamepad *pad, u16 button)
{
	pad->wheel_button = button;
	input_report_key(pad->input, button, 1);
	input_sync(pad->input);
	schedule_delayed_work(&pad->wheel_work, msecs_to_jiffies(WHEEL_PULSE_MS));
}

static void gamepad_wheel_step(struct work_struct *work)
{
	struct tartarus_gamepad *pad =
		container_of(to_delayed_work(work), struct tartarus_gamepad, wheel_work);
	unsigned long flags;
	u16 button;

	spin_lock_irqsave(&pad->lock, flags);
	if (pad->wheel_button) {
		input_report_key(pad->input, pad->wheel_button, 0);
		input_sync(pad->input);
		pad->wheel_button = 0;
		/* Leave a gap so a polling game can see consecutive taps. */
		schedule_delayed_work(&pad->wheel_work, msecs_to_jiffies(WHEEL_PULSE_MS));
	} else if (kfifo_get(&pad->wheel_queue, &button)) {
		gamepad_wheel_press(pad, button);
	} else {
		pad->wheel_active = false;
	}
	spin_unlock_irqrestore(&pad->lock, flags);
}

static int gamepad_attach(struct drvdata *data)
{
	struct tartarus_gamepad *pad;
	struct input_dev *input;
	int status = -ENOMEM;
	int i;

	mutex_lock(&gamepad_devices_lock);
	list_for_each_entry(pad, &gamepad_devices, devices) {
		if (pad->usb == data->parent)
			goto attached;
	}

	pad = kzalloc(sizeof(*pad), GFP_KERNEL);
	if (!pad)
		goto unlock;

	input = input_allocate_device();
	if (!input)
		goto free_pad;

	pad->usb = data->parent;
	pad->input = input;
	spin_lock_init(&pad->lock);
	INIT_KFIFO(pad->wheel_queue);
	INIT_DELAYED_WORK(&pad->wheel_work, gamepad_wheel_step);

	usb_make_path(pad->usb, pad->phys, sizeof(pad->phys));
	strlcat(pad->phys, "/input0", sizeof(pad->phys));
	input->name = "Razer Tartarus V2 Joystick";
	input->phys = pad->phys;
	input->id.bustype = BUS_USB;
	input->id.vendor = VENDOR_ID;
	input->id.product = PRODUCT_ID;
	input->id.version = le16_to_cpu(pad->usb->descriptor.bcdDevice);
	input->dev.parent = &pad->usb->dev;

	for (i = 1; i <= WHEEL_DOWN_BUTTON; i++)
		input_set_capability(input, EV_KEY, joystick_button_code(i));
	input_set_abs_params(input, ABS_HAT0X, -1, 1, 0, 0);
	input_set_abs_params(input, ABS_HAT0Y, -1, 1, 0, 0);

	status = input_register_device(input);
	if (status)
		goto free_input;
	list_add(&pad->devices, &gamepad_devices);

attached:
	pad->interfaces++;
	data->gamepad = pad;
	status = 0;
	goto unlock;

free_input:
	input_free_device(input);
free_pad:
	kfree(pad);
unlock:
	mutex_unlock(&gamepad_devices_lock);
	return status;
}

/* Call after this interface has stopped delivering reports. */
static void gamepad_detach(struct drvdata *data)
{
	struct tartarus_gamepad *pad = data->gamepad;
	unsigned long flags;
	int i;

	mutex_lock(&gamepad_devices_lock);
	if (data->inum == MOUSE_INUM)
		cancel_delayed_work_sync(&pad->wheel_work);

	spin_lock_irqsave(&pad->lock, flags);
	if (data->inum == KBD_INUM) {
		for (i = 1; i < ARRAY_SIZE(joystick_usages); i++)
			input_report_key(pad->input, joystick_button_code(i), 0);
		input_report_abs(pad->input, ABS_HAT0X, 0);
		input_report_abs(pad->input, ABS_HAT0Y, 0);
	} else {
		kfifo_reset(&pad->wheel_queue);
		if (pad->wheel_button)
			input_report_key(pad->input, pad->wheel_button, 0);
		pad->wheel_button = 0;
		pad->wheel_active = false;
		input_report_key(pad->input, joystick_button_code(WHEEL_CLICK_BUTTON), 0);
	}
	input_sync(pad->input);
	spin_unlock_irqrestore(&pad->lock, flags);

	if (!--pad->interfaces) {
		list_del(&pad->devices);
		input_unregister_device(pad->input);
		kfree(pad);
	}
	mutex_unlock(&gamepad_devices_lock);
}

static void gamepad_keyboard_report(struct tartarus_gamepad *pad,
				    const u8 *report, int size)
{
	const u8 *keys;
	unsigned long flags;
	int i;
	int num_keys;

	if (size != KEYLIST_LEN)
		return;
	keys = report + 2;
	num_keys = size - 2;

	spin_lock_irqsave(&pad->lock, flags);
	input_report_key(pad->input, joystick_button_code(KEY_16_BUTTON),
			 report[0] & MODKEY_SHIFT);
	input_report_key(pad->input, joystick_button_code(THUMB_BUTTON),
			 report[0] & MODKEY_ALT);

	/* Rollover errors are not a new snapshot of held keys. */
	if (memchr(keys, 1, num_keys) || memchr(keys, 2, num_keys) ||
	    memchr(keys, 3, num_keys))
		goto sync;

	for (i = 1; i < ARRAY_SIZE(joystick_usages); i++) {
		u8 usage = joystick_usages[i];

		if (usage != RZKEY_16 && usage != RZKEY_CIRCLE)
			input_report_key(pad->input, joystick_button_code(i),
					 memchr(keys, usage, num_keys) != NULL);
	}
	input_report_abs(pad->input, ABS_HAT0X,
			 (memchr(keys, RZKEY_THMB_R, num_keys) != NULL) -
			 (memchr(keys, RZKEY_THMB_L, num_keys) != NULL));
	input_report_abs(pad->input, ABS_HAT0Y,
			 (memchr(keys, RZKEY_THMB_D, num_keys) != NULL) -
			 (memchr(keys, RZKEY_THMB_U, num_keys) != NULL));
sync:
	input_sync(pad->input);
	spin_unlock_irqrestore(&pad->lock, flags);
}

static void gamepad_mouse_report(struct tartarus_gamepad *pad,
				 const u8 *report, int size)
{
	unsigned long flags;
	int delta;
	u16 button;

	if (size < 4)
		return;

	delta = (s8)report[3];
	spin_lock_irqsave(&pad->lock, flags);
	input_report_key(pad->input, joystick_button_code(WHEEL_CLICK_BUTTON),
			 report[0] & MWHEEL_BTN);
	input_sync(pad->input);
	if (delta) {
		int detents = abs(delta);

		button = joystick_button_code(delta > 0 ? WHEEL_UP_BUTTON : WHEEL_DOWN_BUTTON);
		if (!pad->wheel_active) {
			pad->wheel_active = true;
			gamepad_wheel_press(pad, button);
			detents--;
		}
		while (detents-- && kfifo_put(&pad->wheel_queue, button))
			;
	}
	spin_unlock_irqrestore(&pad->lock, flags);
}

static int tartarus_probe(struct hid_device *dev, const struct hid_device_id *id)
{
	struct usb_interface *intf = to_usb_interface(dev->dev.parent);
	u8 inum = intf->cur_altsetting->desc.bInterfaceNumber;
	struct drvdata *data;
	int status;

	/* Claim the auxiliary interface to suppress its generic keyboard input. */
	if (inum == EXT_INUM)
		return 0;
	if (inum != KBD_INUM && inum != MOUSE_INUM)
		return -ENODEV;

	data = kzalloc(sizeof(*data), GFP_KERNEL);
	if (!data)
		return -ENOMEM;

	data->inum = inum;
	data->parent = interface_to_usbdev(intf);
	hid_set_drvdata(dev, data);

	status = hid_parse(dev);
	if (status)
		goto free_data;

	status = gamepad_attach(data);
	if (status)
		goto free_data;

	status = hid_hw_start(dev, HID_CONNECT_DRIVER);
	if (status)
		goto detach;

	status = hid_hw_open(dev);
	if (!status)
		return 0;

	hid_hw_stop(dev);
detach:
	gamepad_detach(data);
free_data:
	hid_set_drvdata(dev, NULL);
	kfree(data);
	return status;
}

static void tartarus_remove(struct hid_device *dev)
{
	struct drvdata *data = hid_get_drvdata(dev);

	if (!data)
		return;

	hid_hw_close(dev);
	hid_hw_stop(dev);
	gamepad_detach(data);
	hid_set_drvdata(dev, NULL);
	kfree(data);
}

static int tartarus_raw_event(struct hid_device *dev, struct hid_report *report,
			      u8 *data, int size)
{
	struct drvdata *intf = hid_get_drvdata(dev);

	if (!intf || !intf->gamepad)
		return 0;

	if (intf->inum == KBD_INUM)
		gamepad_keyboard_report(intf->gamepad, data, size);
	else
		gamepad_mouse_report(intf->gamepad, data, size);

	return 0;
}

static const struct hid_device_id tartarus_ids[] = {
	{ HID_USB_DEVICE(VENDOR_ID, PRODUCT_ID) },
	{ }
};
MODULE_DEVICE_TABLE(hid, tartarus_ids);

static struct hid_driver hid_tartarus = {
	.name = "hid-tartarus",
	.id_table = tartarus_ids,
	.probe = tartarus_probe,
	.remove = tartarus_remove,
	.raw_event = tartarus_raw_event,
};
module_hid_driver(hid_tartarus);

MODULE_AUTHOR("Drayux");
MODULE_DESCRIPTION("Generic joystick driver for the Razer Tartarus V2");
MODULE_LICENSE("GPL");
MODULE_VERSION("0.1.3");
