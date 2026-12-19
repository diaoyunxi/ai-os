#ifndef AI_UEFI_H
#define AI_UEFI_H

/* AI OS 最小 UEFI 2.x 绑定：只定义引导程序真正用到的协议与字段。
   结构体按 UEFI 规范逐字段对齐，未使用的函数指针以 uint64_t 占位以固定偏移。 */
#include <stdint.h>
#include <stddef.h>

#define EFIAPI __attribute__((ms_abi))

typedef uint64_t  UINTN;
typedef int64_t   INTN;
typedef uint16_t  CHAR16;
typedef uint64_t  EFI_STATUS;
typedef void     *EFI_HANDLE;

#define EFI_SUCCESS              0ULL
#define EFIERR(a)               (0x8000000000000000ULL | (UINTN)(a))
#define EFI_LOAD_ERROR          EFIERR(1)
#define EFI_INVALID_PARAMETER   EFIERR(2)
#define EFI_UNSUPPORTED         EFIERR(3)
#define EFI_BAD_BUFFER_SIZE     EFIERR(4)
#define EFI_BUFFER_TOO_SMALL    EFIERR(5)
#define EFI_NOT_READY           EFIERR(6)
#define EFI_DEVICE_ERROR        EFIERR(7)
#define EFI_OUT_OF_RESOURCES    EFIERR(9)
#define EFI_NOT_FOUND           EFIERR(14)
#define EFI_ERROR(s)            ((INTN)(s) < 0)

/* EFI_MEMORY_TYPE / EFI_ALLOCATE_TYPE */
#define EfiLoaderData           2u
#define AllocateAnyPages        0u
#define AllocateAddress         2u
#define EfiConventionalMemory   7u

#define EFI_FILE_MODE_READ      0x0000000000000001ULL
#define EFI_FILE_DIRECTORY      0x0000000000000010ULL
#define PAGE_SIZE               0x1000ULL

struct efi_guid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t  data4[8];
};

struct efi_table_header {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
};

struct efi_memory_descriptor {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t pages;
    uint64_t attribute;
};

struct efi_simple_text_output_protocol {
    EFI_STATUS (EFIAPI *reset)(struct efi_simple_text_output_protocol *, uint8_t);
    EFI_STATUS (EFIAPI *output_string)(struct efi_simple_text_output_protocol *, CHAR16 *);
    uint64_t pad[9];        /* TestString, QueryMode, ... Mode */
};

typedef EFI_STATUS (EFIAPI *efi_allocate_pages_fn)(uint32_t, uint32_t, UINTN, uint64_t *);
typedef EFI_STATUS (EFIAPI *efi_get_memory_map_fn)(UINTN *, struct efi_memory_descriptor *, UINTN *, UINTN *, uint32_t *);
typedef EFI_STATUS (EFIAPI *efi_allocate_pool_fn)(uint32_t, UINTN, void **);
typedef EFI_STATUS (EFIAPI *efi_free_pool_fn)(void *);
typedef EFI_STATUS (EFIAPI *efi_handle_protocol_fn)(EFI_HANDLE, const struct efi_guid *, void **);
typedef EFI_STATUS (EFIAPI *efi_exit_boot_services_fn)(EFI_HANDLE, UINTN);
typedef EFI_STATUS (EFIAPI *efi_locate_protocol_fn)(const struct efi_guid *, void *, void **);
typedef EFI_STATUS (EFIAPI *efi_locate_device_path_fn)(const struct efi_guid *,
                                                       void **, EFI_HANDLE *);
typedef EFI_STATUS (EFIAPI *efi_locate_handle_buffer_fn)(uint32_t,
                                                        const struct efi_guid *,
                                                        void *, UINTN *, EFI_HANDLE **);

struct efi_boot_services {
    struct efi_table_header hdr;                       /* 0x00 */
    uint64_t raise_tpl;                                /* 0x18 */
    uint64_t restore_tpl;                              /* 0x20 */
    efi_allocate_pages_fn allocate_pages;              /* 0x28 */
    uint64_t free_pages;                               /* 0x30 */
    efi_get_memory_map_fn get_memory_map;              /* 0x38 */
    efi_allocate_pool_fn allocate_pool;                /* 0x40 */
    efi_free_pool_fn free_pool;                        /* 0x48 */
    uint64_t pad_50_90[9];                             /* 0x50..0x90 */
    efi_handle_protocol_fn handle_protocol;            /* 0x98 */
    uint64_t reserved_a0;                              /* 0xa0 */
    uint64_t register_protocol_notify;                 /* 0xa8 */
    uint64_t locate_handle;                            /* 0xb0 */
    efi_locate_device_path_fn locate_device_path;      /* 0xb8 */
    uint64_t pad_c0_e0[5];                             /* 0xc0..0xe0 */
    efi_exit_boot_services_fn exit_boot_services;      /* 0xe8 */
    uint64_t pad_f0_130[9];                            /* 0xf0..0x130 */
    efi_locate_handle_buffer_fn locate_handle_buffer;  /* 0x138 */
    efi_locate_protocol_fn locate_protocol;            /* 0x140 */
};

struct efi_system_table {
    struct efi_table_header hdr;                        /* 0x00 */
    CHAR16 *firmware_vendor;                           /* 0x18 */
    uint32_t firmware_revision;                        /* 0x20 */
    uint32_t pad1;                                     /* 0x24 */
    EFI_HANDLE console_in_handle;                      /* 0x28 */
    void *con_in;                                      /* 0x30 */
    EFI_HANDLE console_out_handle;                     /* 0x38 */
    struct efi_simple_text_output_protocol *con_out;   /* 0x40 */
    EFI_HANDLE standard_error_handle;                  /* 0x48 */
    struct efi_simple_text_output_protocol *std_err;   /* 0x50 */
    void *runtime_services;                            /* 0x58 */
    struct efi_boot_services *boot_services;           /* 0x60 */
    UINTN number_of_table_entries;                     /* 0x68 */
    void *configuration_table;                         /* 0x70 */
};

/* ---- 文件协议 ---- */
struct efi_file_protocol;

struct efi_simple_file_system_protocol {
    uint64_t revision;
    EFI_STATUS (EFIAPI *open_volume)(struct efi_simple_file_system_protocol *,
                                     struct efi_file_protocol **);
};

struct efi_file_protocol {
    uint64_t revision;                                                  /* 0x00 */
    EFI_STATUS (EFIAPI *open)(struct efi_file_protocol *,
                              struct efi_file_protocol **, CHAR16 *,
                              uint64_t, uint64_t);                        /* 0x08 */
    EFI_STATUS (EFIAPI *close)(struct efi_file_protocol *);             /* 0x10 */
    uint64_t delete_fn;                                                 /* 0x18 */
    EFI_STATUS (EFIAPI *read)(struct efi_file_protocol *, UINTN *, void *); /* 0x20 */
    uint64_t write_fn;                                                  /* 0x28 */
    uint64_t get_position;                                              /* 0x30 */
    uint64_t set_position;                                              /* 0x38 */
    EFI_STATUS (EFIAPI *get_info)(struct efi_file_protocol *,
                                  const struct efi_guid *, UINTN *, void *); /* 0x40 */
    uint64_t set_info;                                                  /* 0x48 */
    uint64_t flush;                                                     /* 0x50 */
};

struct efi_time {
    uint16_t year, month, day, hour, minute, second, pad1;
    uint32_t nanosecond;
    int16_t timezone;
    uint8_t daylight, pad2;
};

struct efi_file_info {                       /* FileName 固定位于偏移 0x50 */
    uint64_t size;
    uint64_t file_size;
    uint64_t physical_size;
    struct efi_time create_time;
    struct efi_time last_access_time;
    struct efi_time modification_time;
    uint64_t attribute;
    CHAR16 file_name[];
};

/* ---- 图形输出协议 ---- */
struct efi_gop_mode_info {
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t pixel_information[4];
    uint32_t pixels_per_scan_line;
};

struct efi_gop_mode {
    uint32_t max_mode;
    uint32_t mode;
    struct efi_gop_mode_info *info;
    UINTN size_of_info;
    uint64_t framebuffer_base;
    UINTN framebuffer_size;
};

struct efi_graphics_output_protocol {
    uint64_t query_mode;
    uint64_t set_mode;
    uint64_t blt;
    struct efi_gop_mode *mode;
};

/* ---- Loaded Image ---- */
struct efi_loaded_image_protocol {
    uint32_t revision;
    uint32_t pad;
    EFI_HANDLE parent_handle;
    struct efi_system_table *system_table;
    EFI_HANDLE device_handle;
    void *file_path;
    uint64_t reserved;
    uint32_t load_options_size;
    uint32_t pad2;
    void *load_options;
    void *image_base;
    uint64_t image_size;
};

static const struct efi_guid g_efi_loaded_image_protocol_guid = {
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e,0x3f,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};
/* UEFI 2.x EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID
   = 0964E5B2-6459-11D2-8E39-00A0C969723B （EDK2 SimpleFileSystem.h） */
static const struct efi_guid g_efi_simple_file_system_protocol_guid = {
    0x0964e5b2, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};
static const struct efi_guid g_efi_file_info_guid = {
    0x09576e92, 0x6d3f, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};
static const struct efi_guid g_efi_graphics_output_protocol_guid = {
    0x9042a9de, 0x23dc, 0x4a38, {0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a}
};

/* ---- 设备路径协议 ---- */
#define EFI_DP_TYPE_END      0x7fu
#define EFI_DP_TYPE_MEDIA    0x04u
#define EFI_DP_MEDIA_HD      0x01u   /* HARDDRIVE_DEVICE_PATH */
#define EFI_DP_MEDIA_CDROM   0x02u   /* CDROM_DEVICE_PATH（El Torito） */
#define EFI_DP_END_ENTIRE    0xffu

struct efi_device_path_protocol {
    uint8_t  type;
    uint8_t  subtype;
    uint16_t length;
} __attribute__((packed));

struct efi_hard_drive_device_path {
    struct efi_device_path_protocol hdr;
    uint32_t partition_number;
    uint64_t partition_start;
    uint64_t partition_size;
    uint8_t  signature[16];
    uint8_t  mbr_type;
    uint8_t  signature_type;
} __attribute__((packed));

static const struct efi_guid g_efi_device_path_protocol_guid = {
    0x09576e91, 0x6d3f, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};

/* ---- Block I/O 协议 ---- */
struct efi_block_io_media {
    uint32_t media_id;
    uint8_t  removable_media;
    uint8_t  media_present;
    uint8_t  logical_partition;
    uint8_t  read_only;
    uint8_t  write_caching;
    uint8_t  pad[3];
    uint32_t block_size;
    uint32_t io_align;
    uint64_t last_block;
};

struct efi_block_io_protocol {
    uint64_t revision;
    struct efi_block_io_media *media;
    uint64_t reset;
    uint64_t read_blocks;
    uint64_t write_blocks;
    uint64_t flush_blocks;
};

static const struct efi_guid g_efi_block_io_protocol_guid = {
    0x964e5b21, 0x6459, 0x11d2, {0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b}
};

#endif /* AI_UEFI_H */
