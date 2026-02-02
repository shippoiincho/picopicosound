// C Wrapper function for lcd_display library

#include <stdio.h>
#include <stdint.h>
#include "lcd_display.hpp"
#include "lcd.h"

LCDdisplay myLCD(5,6,7,8,2,4,16,2);

void lcd_init(void) {
    myLCD.init();
    return;
}

void lcd_clear() {
    myLCD.clear();
    return;
}

void lcd_gotopos(int pos, int line) {

    myLCD.goto_pos(pos,line);
    return;
}

void lcd_print(const char *str) {
    myLCD.print(str);
    return;
}

void lcd_dislay_on(void) {
    myLCD.display_on();
    return;
}

void lcd_dislay_off(void) {
    myLCD.display_off();
    return;
}
