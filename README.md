# Pico Pico Sound Player

VGZ File Player for Raspberry Pi Pico with NES APU Emulation.

## 使い方

Pico の LittleFS 上に置いた VGZ ファイルを再生します。
ファミコン音源(NES APU)にのみ対応しています。

## 配線など

```
// Sound out
// GP0: PWM out
//
// HD44780 compatible LCD 
// GP2: LCD RS
// GP3: LCD RW (NOT CONNECTED)
// GP4: LCD E
// GP5: LCD DB4
// GP6: LCD DB5
// GP7: LCD DB6
// GP8: LCD DB7
//
// Switch
// GP9:   SW back
// GP10:  SW forward
// GP11:  SW Play
```

LCD は HD44780 (または互換コントローラ)を使ったパラレルタイプの LCD を使います。
LCD の VDD は Pico の 5V (VBUS/VSYS) と接続します。RW は Pico と接続せずに、GND と接続します。

## ファイルの置き方

LittleFS イメージ(1.5MiB) を 0x10080000 からおいてください。
詳しくは、[こちらの記事](https://shippoiincho.github.io/posts/39/)を参照ください。

ディレクトリは以下のような構成にします。
ルート直下にはディレクトリしかおけません。ファイルは一段下のディレクトリ内に置きます。
それ以上深いところにファイルをおいても認識しません。

```
/test00/test00.vgz
       /test01.vgz
/test10/test10.vgz
       /test11.vgz

```


## 使用ライブラリ

NES APU Emulation
- [nofendo](https://github.com/nwagyu/nofrendo)

GZIP Uncompression
- [uzlib](https://github.com/pfalcon/uzlib)

HD44780 LCD Driver
- [pi-pico-LCD](https://github.com/martinkooij/pi-pico-LCD)