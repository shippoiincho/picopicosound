#ifdef __cplusplus
extern "C" {
#endif
void lcd_init(void);
void lcd_clear();
void lcd_gotopos(int pos, int line);
void lcd_print(const char *str);
void lcd_dislay_on(void);
void lcd_dislay_off(void);
#ifdef __cplusplus
}
#endif