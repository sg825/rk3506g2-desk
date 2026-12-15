// SPDX-License-Identifier: GPL-2.0-only
// Optional WS2812B chain on SPI1 MOSI / RM_IO9 through a level shifter.
// The single-port RevF board has neither this connection nor this LED chain.
#include <linux/module.h>
#include <linux/spi/spi.h>
#include <linux/mutex.h>
#include <linux/led-class-multicolor.h>
#include <dt-bindings/leds/common.h>

#define LED_COUNT 8
#define RESET_BYTES 96 /* 320us low at 2.4MHz, before and after every frame. */
struct orb_strip;
struct orb_led {
    struct led_classdev_mc mc;
    struct mc_subled colors[3];
    struct orb_strip *strip;
    unsigned int index;
};
struct orb_strip {
    struct spi_device *spi;
    struct mutex lock;
    struct orb_led leds[LED_COUNT];
    u8 frame[RESET_BYTES * 2 + LED_COUNT * 9];
};

static void orb_encode(u8 value, u8 *out)
{
    u32 encoded = 0;
    int bit;
    for (bit = 7; bit >= 0; bit--)
        encoded = (encoded << 3) | ((value & BIT(bit)) ? 6 : 4);
    out[0] = encoded >> 16;
    out[1] = encoded >> 8;
    out[2] = encoded;
}

static int orb_flush(struct orb_strip *s)
{
    unsigned int i;
    for (i = 0; i < LED_COUNT; i++) {
        u8 *out = s->frame + RESET_BYTES + i * 9;
        orb_encode(s->leds[i].colors[1].brightness, out); /* GRB wire order */
        orb_encode(s->leds[i].colors[0].brightness, out + 3);
        orb_encode(s->leds[i].colors[2].brightness, out + 6);
    }
    return spi_write(s->spi, s->frame, sizeof(s->frame));
}

static int orb_brightness(struct led_classdev *cdev, enum led_brightness value)
{
    struct led_classdev_mc *mc = lcdev_to_mccdev(cdev);
    struct orb_led *led = container_of(mc, struct orb_led, mc);
    int ret;
    mutex_lock(&led->strip->lock);
    led_mc_calc_color_components(mc, value);
    ret = orb_flush(led->strip);
    mutex_unlock(&led->strip->lock);
    return ret;
}

static int orb_probe(struct spi_device *spi)
{
    struct orb_strip *s;
    unsigned int i, c;
    int ret;
    s = devm_kzalloc(&spi->dev, sizeof(*s), GFP_KERNEL);
    if (!s) return -ENOMEM;
    spi->mode = SPI_MODE_0;
    spi->bits_per_word = 8;
    spi->max_speed_hz = 2400000;
    ret = spi_setup(spi);
    if (ret) return ret;
    s->spi = spi;
    mutex_init(&s->lock);
    spi_set_drvdata(spi, s);
    for (i = 0; i < LED_COUNT; i++) {
        struct orb_led *led = &s->leds[i];
        led->strip = s; led->index = i;
        led->mc.num_colors = 3; led->mc.subled_info = led->colors;
        led->colors[0].color_index = LED_COLOR_ID_RED;
        led->colors[1].color_index = LED_COLOR_ID_GREEN;
        led->colors[2].color_index = LED_COLOR_ID_BLUE;
        for (c = 0; c < 3; c++) led->colors[c].intensity = 255;
        led->mc.led_cdev.name = devm_kasprintf(&spi->dev, GFP_KERNEL, "hw-orb:rgb:%u", i);
        if (!led->mc.led_cdev.name) return -ENOMEM;
        led->mc.led_cdev.max_brightness = 255;
        led->mc.led_cdev.brightness_set_blocking = orb_brightness;
        ret = devm_led_classdev_multicolor_register(&spi->dev, &led->mc);
        if (ret) return ret;
    }
    /* Default off; use one uninterrupted SPI transfer for the entire chain. */
    ret = orb_flush(s);
    if (ret) return ret;
    dev_info(&spi->dev, "8 WS2812 LEDs registered, default off\n");
    return 0;
}

static void orb_shutdown(struct spi_device *spi)
{
    struct orb_strip *s = spi_get_drvdata(spi);
    unsigned int i,c;
    mutex_lock(&s->lock);
    for (i=0;i<LED_COUNT;i++) for(c=0;c<3;c++) s->leds[i].colors[c].brightness=0;
    orb_flush(s);
    mutex_unlock(&s->lock);
}
static const struct of_device_id orb_match[] = {
    { .compatible = "hw-orb,ws2812-spi" }, {}
};
MODULE_DEVICE_TABLE(of, orb_match);
static struct spi_driver orb_driver = {
    .driver = { .name = "hw-orb-ws2812", .of_match_table = orb_match },
    .probe = orb_probe, .shutdown = orb_shutdown,
};
module_spi_driver(orb_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("HW Orb eight-pixel WS2812B SPI LED chain");
