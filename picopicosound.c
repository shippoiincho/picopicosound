// Pico Pico Sound
// VGM(VGZ) file player with NES sound chip emulation
//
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

#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/timer.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/vreg.h"
#include "hardware/pwm.h"
#include "hardware/dma.h"
#include "lfs.h"

#include "lcd.h"

#include "uzlib/uzlib.h"
#include "nofendo/nes_apu.h"

#define DEBUG 1
#define LCD_DISPLAY 1

#define HW_FLASH_STORAGE_MEGABYTES 2

// Define the flash sizes
// This is the setup to read a block of the flash from the end 
#define BLOCK_SIZE_BYTES (FLASH_SECTOR_SIZE)
#define HW_SYSTEM_RESERVED  512     // 512KiB for System reserved
// Use the outcome of HW_FLASH_STORAGE_BYTES for creating the little file system
// Example calculation when using 2MB FLASH as defined in msxemulator.h ->  ((2 * 1024) - 512) * 1024 = 1572864
#define HW_FLASH_STORAGE_BYTES  (((HW_FLASH_STORAGE_MEGABYTES * 1024) - HW_SYSTEM_RESERVED) * 1024)
#define HW_FLASH_STORAGE_BASE   (1024*1024*HW_FLASH_STORAGE_MEGABYTES - HW_FLASH_STORAGE_BYTES) 

#define DICTSIZE 32768

#define SAMPLING_FREQ 44100
#define SOUND_BUFFER_SIZE 0x1000

repeating_timer_t timer;

lfs_t lfs;
lfs_file_t lfs_file;
lfs_dir_t lfs_root,lfs_dir;

#define PWM_PIN 0

uint32_t pwm_slice_num;

uint8_t sound_buffer[SOUND_BUFFER_SIZE];
volatile uint32_t sound_in=0;
volatile uint32_t sound_out=0;

uint8_t *uzlib_dict;

unsigned char dirname[128];
unsigned char filename[128];

uint32_t lastkeys,lastscan;
volatile uint32_t playsamples;  

bool __not_in_flash_func(sound_handler)(struct repeating_timer *t) {

    if(sound_in!=sound_out) {
        pwm_set_chan_level(pwm_slice_num,PWM_CHAN_A,sound_buffer[sound_out]);

        sound_out++;
        if(sound_out>=SOUND_BUFFER_SIZE) {
            sound_out=0;
        }

    } else {
        pwm_set_chan_level(pwm_slice_num,PWM_CHAN_A,0x80);

    }

    playsamples++;

    return true;

}

// LittleFS

int pico_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *buffer, lfs_size_t size)
{
    uint32_t fs_start = XIP_BASE + HW_FLASH_STORAGE_BASE;
    uint32_t addr = fs_start + (block * c->block_size) + off;
    
//    printf("[FS] READ: %p, %d\n", addr, size);
    
    memcpy(buffer, (unsigned char *)addr, size);
    return 0;
}

int pico_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *buffer, lfs_size_t size)
{
    uint32_t fs_start = HW_FLASH_STORAGE_BASE;
    uint32_t addr = fs_start + (block * c->block_size) + off;
    
//    printf("[FS] WRITE: %p, %d\n", addr, size);
        
    uint32_t ints = save_and_disable_interrupts();
    multicore_lockout_start_blocking();     // pause another core
    flash_range_program(addr, (const uint8_t *)buffer, size);
    multicore_lockout_end_blocking();
    restore_interrupts(ints);
        
    return 0;
}

int pico_erase(const struct lfs_config *c, lfs_block_t block)
{           
    uint32_t fs_start = HW_FLASH_STORAGE_BASE;
    uint32_t offset = fs_start + (block * c->block_size);
    
//    printf("[FS] ERASE: %p, %d\n", offset, block);
        
    uint32_t ints = save_and_disable_interrupts();   
    multicore_lockout_start_blocking();     // pause another core
    flash_range_erase(offset, c->block_size);  
    multicore_lockout_end_blocking();
    restore_interrupts(ints);

    return 0;
}

int pico_sync(const struct lfs_config *c)
{
    return 0;
}

// configuration of the filesystem is provided by this struct
const struct lfs_config PICO_FLASH_CFG = {
    // block device operations
    .read  = &pico_read,
    .prog  = &pico_prog,
    .erase = &pico_erase,
    .sync  = &pico_sync,

    // block device configuration
    .read_size = FLASH_PAGE_SIZE, // 256
    .prog_size = FLASH_PAGE_SIZE, // 256
    
    .block_size = BLOCK_SIZE_BYTES, // 4096
    .block_count = HW_FLASH_STORAGE_BYTES / BLOCK_SIZE_BYTES, // 352
    .block_cycles = 16, // ?
    
    .cache_size = FLASH_PAGE_SIZE, // 256
    .lookahead_size = FLASH_PAGE_SIZE,   // 256    
};

uint8_t getkey() {

    uint32_t newkeys;
    uint32_t newkeys2;
    uint8_t val;

    if(lastscan==playsamples) {
        return 7;
    }
    lastscan=playsamples;

    newkeys=gpio_get_all()>>9;
    newkeys&=7;

    sleep_us(1);

    newkeys2=gpio_get_all()>>9;
    newkeys2&=7;

    if(newkeys!=newkeys2) {
        return 7;
    }

    if(newkeys==lastkeys) {
        return 7;
    }

#ifdef DEBUG
printf("KEY %x %x\n",newkeys,lastkeys);

#endif

    val=7;

    if(((lastkeys&1)!=0)&&(newkeys&1)==0) {
        val&=6;
    }

    if(((lastkeys&2)!=0)&&(newkeys&2)==0) {
        val&=5;
    }

    if(((lastkeys&4)!=0)&&(newkeys&4)==0) {
        val&=3;
    }

    lastkeys=newkeys;

    return val;

}

int stream_read(struct uzlib_uncomp *d) {

    char ch;
    lfs_ssize_t res;

    res=lfs_file_read(&lfs,&lfs_file,&ch,1);

//printf("[%02x]",ch);

    if(res!=0) {
        return (unsigned int)ch;
    } else {
        return -1;
    }


}

int gunzip_read(struct uzlib_uncomp *d) {

    unsigned char uncompressed;
    int uzlib_res;

        d->dest = &uncompressed;
        d->dest_limit = &uncompressed;

//        uzlib_res = uzlib_uncompress_chksum(&d);
        uzlib_res = uzlib_uncompress(d);

    if(uzlib_res>=0) {
        return (unsigned char)uncompressed;
    } else {
//        printf("!");
        return uzlib_res;
    }

}

void gunzip_seek(struct uzlib_uncomp *d,uint32_t ptr) {

    int uzlib_res;

    //
    // RESTART uzlib

    lfs_file_seek(&lfs,&lfs_file,0,LFS_SEEK_SET);

    free(uzlib_dict);
    uzlib_dict=malloc(DICTSIZE);

    uzlib_uncompress_init(d, uzlib_dict, DICTSIZE);

    d->source = NULL;
    d->source_limit = NULL;
    d->source_read_cb = stream_read;

    uzlib_res = uzlib_gzip_parse_header(d);
    if (uzlib_res != TINF_OK) {
#ifdef DEBUG
        printf("Error parsing header: %d\n", uzlib_res);
#endif
        exit(1);
    }

    // SKIP

    for(int i=0;i<ptr;i++) {
        uzlib_res = gunzip_read(d);

//        if (uzlib_res != TINF_OK) {
        if (uzlib_res <0) {
//            printf("!");            
        }        
    }

}

// Count directory entries of /

int count_root(){

    struct lfs_info lfs_dir_info;
    uint32_t num_root;

    lfs_dir_open(&lfs,&lfs_root,"/");

    num_root=0;

    while(1) {

        int res= lfs_dir_read(&lfs,&lfs_root,&lfs_dir_info);
        if(res<=0) {   
            break;
        }

        if(lfs_dir_info.type==LFS_TYPE_DIR) {
#ifdef DEBUG
            printf("%s\n",lfs_dir_info.name);
#endif
            num_root++;
        }

    }

    lfs_dir_close(&lfs,&lfs_root);

    return num_root;

}

int32_t get_root_dirname(uint32_t dir_selected) {

    struct lfs_info lfs_dir_info;
    uint32_t num_root;
    uint8_t keys;

    lfs_dir_open(&lfs,&lfs_root,"/");

    num_root=0;

    while(1) {

        int res= lfs_dir_read(&lfs,&lfs_root,&lfs_dir_info);
        if(res<=0) {   
            break;
        }

        if(lfs_dir_info.type==LFS_TYPE_DIR) {
            if(num_root==dir_selected-1) {

                strncpy(dirname,lfs_dir_info.name,127);
            }
            num_root++;
        }

    }    

    lfs_dir_close(&lfs,&lfs_root);

    if(dir_selected>num_root) {
        return -1;
    } else {
        return dir_selected;
    }

}

int select_root(uint32_t dir_selected){

    uint32_t num_root;
    uint8_t keys;
    unsigned char disp[17];

   num_root=count_root();

#ifdef DEBUG
    printf("Entries of root directory: %d\n",num_root);
#endif    

#ifdef LCD_DISPLAY
    lcd_gotopos(0,0);
    lcd_print("Select folder:  ");
#endif 

    if(dir_selected<3) {
        dir_selected=3;
    }

    get_root_dirname(dir_selected);

    #ifdef DEBUG
    printf("Select -> %s\n",dirname);
    #endif

    #ifdef LCD_DISPLAY
            snprintf(disp,16,"%-16s",dirname);
            lcd_gotopos(0,1);
            lcd_print(disp);
    #endif


    // WAIT

    while(true) {

        sleep_us(100);

        keys=getkey();

        if((keys&1)==0) {
            dir_selected--;
            if(dir_selected==2) {
                dir_selected=num_root;
            }
            get_root_dirname(dir_selected);
    #ifdef DEBUG
    printf("Select - %d -> %s\n",dir_selected,dirname);
    #endif

    #ifdef LCD_DISPLAY
            snprintf(disp,16,"%-16s",dirname);
            lcd_gotopos(0,1);
            lcd_print(disp);
    #endif
        }
        
        if((keys&2)==0) {
            dir_selected++;
            if(dir_selected>num_root) {
                dir_selected=3;
            }
            get_root_dirname(dir_selected);
    #ifdef DEBUG
    printf("Select + %d -> %s\n",dir_selected,dirname);
    #endif

    #ifdef LCD_DISPLAY
            snprintf(disp,16,"%-16s",dirname);
            lcd_gotopos(0,1);
            lcd_print(disp);
    #endif

        }


        if((keys&4)==0) {
            break;
        }

    }

    return dir_selected;

}

// 

int count_dir(){

    struct lfs_info lfs_dir_info;
    uint32_t num_files;
    uint8_t lfs_dirname[127];

    sniprintf(lfs_dirname,127,"/%s/",dirname);

    lfs_dir_open(&lfs,&lfs_dir,lfs_dirname);

    num_files=0;

#ifdef LCD_DISPLAY
    lcd_gotopos(0,0);
    lcd_print("Select file:    ");
#endif 

    while(1) {

        int res= lfs_dir_read(&lfs,&lfs_dir,&lfs_dir_info);
        if(res<=0) {   
            break;
        }

        if(lfs_dir_info.type==LFS_TYPE_REG) {
#ifdef DEBUG
            printf("%s\n",lfs_dir_info.name);
#endif
            num_files++;
        }

    }

    lfs_dir_close(&lfs,&lfs_dir);

    return num_files;

}

int32_t get_dir_dirname(uint32_t file_selected) {

    struct lfs_info lfs_dir_info;
    uint32_t num_files;
    uint8_t keys;

    uint8_t lfs_dirname[127];

    sniprintf(lfs_dirname,127,"/%s/",dirname);

    lfs_dir_open(&lfs,&lfs_dir,lfs_dirname);

    num_files=0;

    while(1) {

        int res= lfs_dir_read(&lfs,&lfs_dir,&lfs_dir_info);
        if(res<=0) {   
            break;
        }

        if(lfs_dir_info.type==LFS_TYPE_REG) {
            if(num_files==file_selected-1) {

                strncpy(filename,lfs_dir_info.name,127);
            }
            num_files++;
        }

    }    

    lfs_dir_close(&lfs,&lfs_dir);

    if(file_selected>num_files) {
        return -1;
    } else {
        return file_selected;
    }

}

int select_file(uint32_t file_selected){

    uint32_t num_files;
    uint8_t keys;
    unsigned char disp[17];

   num_files=count_dir();

    #ifdef LCD_DISPLAY
            snprintf(disp,16,"%16s",dirname);
            lcd_gotopos(0,1);
            lcd_print(disp);
    #endif

    if(file_selected<1) {
        file_selected=1;
    }

#ifdef DEBUG
    printf("Entries of directory %s : %d\n",dirname,num_files);
#endif    

    get_dir_dirname(file_selected);

    #ifdef DEBUG
    printf("Select -> %s\n",filename);
    #endif


    #ifdef LCD_DISPLAY
            snprintf(disp,16,"%-16s",filename);
            lcd_gotopos(0,1);
            lcd_print(disp);
    #endif


    // WAIT

    while(true) {

        sleep_us(100);

        keys=getkey();
        
        if((keys&1)==0) {
            file_selected--;
            if(file_selected==0) {
                file_selected=num_files+1;
            }
            get_dir_dirname(file_selected);
    #ifdef DEBUG
    if(file_selected==num_files+1) {
        printf("UP dir\n");
    } else {
        printf("Select - %d -> %s\n",file_selected,filename);  
    }
    #endif
   
    #ifdef LCD_DISPLAY
    if(file_selected==num_files+1) {    
            lcd_gotopos(0,1);
            lcd_print("<..>            ");
    } else {
            snprintf(disp,16,"%-16s",filename);
            lcd_gotopos(0,1);
            lcd_print(disp);
    }
    #endif


        }
        
        if((keys&2)==0) {
            file_selected++;
            if(file_selected>num_files+1) {
                file_selected=1;
            }
            get_dir_dirname(file_selected);
    #ifdef DEBUG
    if(file_selected==num_files+1) {
    printf("Up dir\n");
    } else {
    printf("Select + %d -> %s\n",file_selected,filename);
    }
    #endif

    #ifdef LCD_DISPLAY
    if(file_selected==num_files+1) {    
            lcd_gotopos(0,1);
            lcd_print("<..>            ");
    } else {
            snprintf(disp,16,"%-16s",filename);
            lcd_gotopos(0,1);
            lcd_print(disp);
    }
    #endif

        }


        if((keys&4)==0) {
            break;
        }

    }

    if(file_selected>num_files) {
        return -1;
    } else {
        return file_selected;
    }

}


int main()
{

    struct uzlib_uncomp d;
    uint8_t out;
    unsigned char uncompressed;
    int uzlib_res,paramh,paraml,param;
    uint32_t apu_freq;

//    int16_t sound_render[16];
    uint8_t sound_render[16];

    uint32_t vgmptr;
    uint32_t vgmsamples,lastsamples,totalsamples;
    uint32_t loopptr;
    uint32_t play_end;

    uint8_t vgm_header[0x100];

    int32_t dir_selected,file_selected;
//    uint32_t num_root,num_dir;
//    struct lfs_info lfs_dir_info;    
    uint8_t lfs_filename[256];

    uint8_t sound_temp;
    apu_t *nes_apu;

    vreg_set_voltage(VREG_VOLTAGE_1_20);
    set_sys_clock_khz(200000 ,true);

#ifdef DEBUG
    // DEBUG
    gpio_init(25);
    gpio_set_dir(25,true);
#endif

    // UART
#ifdef DEBUG
    stdio_init_all();

    uart_init(uart0, 115200);

    gpio_set_function(12, GPIO_FUNC_UART);
    gpio_set_function(13, GPIO_FUNC_UART);
#endif

    // Switch

    gpio_init(9);
    gpio_init(10);
    gpio_init(11);

    gpio_set_dir(9,false);
    gpio_set_dir(10,false);
    gpio_set_dir(11,false);    

    gpio_set_pulls(9,true,false);
    gpio_set_pulls(10,true,false);
    gpio_set_pulls(11,true,false);    

    // LCD

#ifdef LCD_DISPLAY

    gpio_init(2);
    gpio_init(4);
    gpio_init(5);
    gpio_init(6);
    gpio_init(7);
    gpio_init(8);

    gpio_set_dir(2,true);   
    gpio_set_dir(4,true);
    gpio_set_dir(5,true);
    gpio_set_dir(6,true);
    gpio_set_dir(7,true);
    gpio_set_dir(8,true);

    lcd_init();
    lcd_clear();
    lcd_dislay_on();

    lcd_gotopos(0,0);
    lcd_print("PicoPico Player");

#endif

    // PWM (GPIO0)

    gpio_init(PWM_PIN);
    gpio_set_function(PWM_PIN,GPIO_FUNC_PWM);
    pwm_slice_num = pwm_gpio_to_slice_num(PWM_PIN);

    pwm_set_wrap(pwm_slice_num, 256);
    pwm_set_chan_level(pwm_slice_num, PWM_CHAN_A, 0x80);
    pwm_set_enabled(pwm_slice_num, true);
    
    memset(sound_buffer,0x80,SOUND_BUFFER_SIZE);

    add_repeating_timer_us(1000000/SAMPLING_FREQ,sound_handler,NULL ,&timer);

    lastkeys=7;

// mount littlefs
    if(lfs_mount(&lfs,&PICO_FLASH_CFG)!=0) {
       // format
       lfs_format(&lfs,&PICO_FLASH_CFG);
       lfs_mount(&lfs,&PICO_FLASH_CFG);
    }

    // TEST file

//       lfs_file_open(&lfs,&lfs_file,"/dq2/02 only lonely boy.vgz",LFS_O_RDONLY);
//    lfs_file_open(&lfs,&lfs_file,"/dq3/30 loto.vgz",LFS_O_RDONLY);
//    lfs_file_open(&lfs,&lfs_file,"/dq3/31 into the legend.vgz",LFS_O_RDONLY);
//        lfs_file_open(&lfs,&lfs_file,"/dq4/44 finale - guiding people.vgz",LFS_O_RDONLY);

    // setip uzlib

    uzlib_init();

    // TOP OF LOOP

    dir_selected=3;
 
    // Directroy selct

    while (true)
    {    

    dir_selected=select_root(dir_selected);

    // File select

    file_selected=1;

    while(true) {

    // Directroy selct

    file_selected=select_file(file_selected);

    if(file_selected<0) {
        // UP dir
        file_selected=1;
        break;
    }

    snprintf(lfs_filename,255,"/%s/%s",dirname,filename);

    #ifdef DEBUG

    printf("Selected filename: %s\n",lfs_filename);

    #endif

lfs_file_open(&lfs,&lfs_file,lfs_filename,LFS_O_RDONLY);

    // PLAY

#ifdef DEBUG


#endif

    uzlib_dict=malloc(DICTSIZE);

    uzlib_uncompress_init(&d, uzlib_dict, DICTSIZE);

    d.source = NULL;
    d.source_limit = NULL;
    d.source_read_cb = stream_read;

    uzlib_res = uzlib_gzip_parse_header(&d);
    if (uzlib_res != TINF_OK) {
#ifdef DEBUG
        printf("Error parsing header: %d\n", uzlib_res);
#endif
        exit(1);
    }

    // Get VGM Header
#ifdef DEBUG
    printf("Persing VGM header\n");
#endif
 
    for(int i=0;i<0x100;i++) {

#ifdef DEBUG
        if((i%16)==0) {printf("%04x:",i);}
#endif

        uzlib_res=gunzip_read(&d);

//        if (uzlib_res != TINF_OK) {
        if (uzlib_res <0) {
//            printf("!");            
        }

#ifdef DEBUG
        printf("%02x ",(unsigned char)uzlib_res);
#endif
        vgm_header[i]=(unsigned char)uzlib_res;

#ifdef DEBUG
        if((i%16)==15) {printf("\n");}
#endif
    }

    vgmptr=vgm_header[0x34]+(vgm_header[0x35]<<8)+0x34;
    apu_freq=vgm_header[0x84]+(vgm_header[0x85]<<8)+(vgm_header[0x86]<<16)+(vgm_header[0x87]<<24);
    totalsamples=vgm_header[0x18]+(vgm_header[0x19]<<8)+(vgm_header[0x1a]<<16)+(vgm_header[0x1b]<<24);
    loopptr=vgm_header[0x1c]+(vgm_header[0x1d]<<8)+(vgm_header[0x1e]<<16)+(vgm_header[0x1f]<<24);

    if(loopptr!=0) {
        loopptr+=0x1c;
    }

#ifdef DEBUG    
    printf("VGM file start at: %x\n",vgmptr);
    printf("APU freq:%d\n",apu_freq); 

    printf("Total samples:%d\n",totalsamples);
    printf("Loop ptr:%x\n",loopptr);

    printf("VGM boody:\n");
#endif

    lcd_gotopos(0,0);
    lcd_print("NOW Playing.....");

    // Initialize NES APU

//    nes_apu = apu_create(apu_freq,SAMPLING_FREQ,60,16);
    nes_apu = apu_create(apu_freq,SAMPLING_FREQ,60,8);

    // Seek VGM Data top

    gunzip_seek(&d,vgmptr);

//  start

    vgmsamples=0;
    lastsamples=0;

    int i=0;
    play_end=0;

//    for(int i=0;i<1024;i++ ){
    while (true) {

//        printf("%05x:%06d:",vgmptr,vgmsamples);

//        if((i%16)==0) {printf("%04x:",i);}

        uzlib_res=gunzip_read(&d);

//        if (uzlib_res != TINF_OK) {
        if (uzlib_res <0) {
//            printf("!");
            while (true);
            {
                /* code */
            }
            
        }

        switch(uzlib_res) {

            case 0x61:
                // WAIT nn

                paraml=gunzip_read(&d);
                paramh=gunzip_read(&d);

                vgmptr+=2;

                if((paraml<0)||(paramh<0)) {
                    // END
                    break;
                }

                param=paraml+paramh*256;
                vgmsamples+=param;

                break;

        case 0x62:
                // WAIT 735

                vgmsamples+=735;
                break;

        case 0x63:
                // WAIT 882

                vgmsamples+=882;
                break;

        case 0x66:
                // END

//        printf("%05x:%06d:",vgmptr,vgmsamples);


                if(loopptr!=0) {

                    printf("Loop\n");

                    gunzip_seek(&d,loopptr);
                    vgmptr=loopptr;

                } else {

                    printf("END\n");
                    play_end=1;

                }

                break;

        case 0x70:
        case 0x71:
        case 0x72:
        case 0x73:
        case 0x74:
        case 0x75:
        case 0x76:
        case 0x77:
        case 0x78:
        case 0x79:
        case 0x7a:
        case 0x7b:
        case 0x7c:
        case 0x7d:
        case 0x7e:        
        case 0x7f:      

                // WAIT n

                vgmsamples+=(uzlib_res-0x6f);
                break;

        case 0xb4:
                // NES APU

//                    printf("%05x:%06d:",vgmptr,vgmsamples);

                paraml=gunzip_read(&d);
                paramh=gunzip_read(&d);

                vgmptr+=2;

                if((paraml<0)||(paramh<0)) {
                    // END
                    break;
                }

                // DEBUG

                // if(paraml==0x12) {
                //     printf("%05x:%06d:",vgmptr,vgmsamples);
                //     printf("DPCM ");
                // }

                if(paraml<0x20) {
                    apu_write(0x4000+paraml,paramh);
                } else if (paraml<0x3e) {
                    apu_write(0x4060+paraml,paramh);
                } else if (param==0x3f) {
                    apu_write(0x4023,paramh);                    
                } else if (param<0x80) {
                    apu_write(0x4000+paraml,paramh);                    
                } else {
//                    printf("?");
                }

//                printf("%x %02x %02x\n",uzlib_res,paraml,paramh);

                break;

        default:

        printf("%05x:%06d:",vgmptr,vgmsamples);

                printf("[%x]\n",uzlib_res);


                break;

        }

        vgmptr++;

        while(lastsamples<vgmsamples) {

            // check buffer vacancy

            while(true) {
                if(sound_in==sound_out) { // EMPTY
                    break;
                }
                if(sound_in>sound_out) {
                    if((sound_out!=0)||(sound_in!=(SOUND_BUFFER_SIZE-1))) {
                        break;
                    }
                } else {
                    if((sound_out-sound_in)>1) {
                        break;
                    }
                } 
            }

            sound_in++;
            if(sound_in>=SOUND_BUFFER_SIZE) {
                sound_in=0;
            }
            
            apu_process(sound_render,1);
            sound_temp=sound_render[0];

            sound_buffer[sound_in]=sound_temp;

            lastsamples++;

            if(getkey()!=7) {
                play_end=1;
            }

        }

        if(play_end) {
            lfs_file_close(&lfs,&lfs_file);
            free(uzlib_dict);
            break;
        }

    }

    } // FILE SELECT

    } // DIR SELECT

}
