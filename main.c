#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* ================= 常數定義 ================= */

#define FILE_FORMAL      "logistics_data.dat"
#define FILE_DEMO        "logistics_demo.dat"
#define SAVE_HEADER_V4   "LOGISTICS_SAVE_V4"
#define SAVE_FOOTER_V4   "END_OF_SAVE"

#define MAX_WEIGHT_KG    50000.0
#define MAX_WEIGHT_G     50000000L
#define MIN_COORD        -10000.0
#define MAX_COORD         10000.0
#define MAX_STEP_HOURS   720

/* 區域定義 */
#define ZONE_NORTH       1
#define ZONE_CENTRAL     2
#define ZONE_SOUTH       3
#define ZONE_ALL         4 /* 車輛專用：全區支援 */

/* 訂單優先度 */
#define PRIO_URGENT      1
#define PRIO_HIGH        2
#define PRIO_NORMAL      3

/* 訂單狀態 */
#define ORD_PENDING      0 /* 待配送 */
#define ORD_ASSIGNED     1 /* 已指派（在車裝載，未發車） */
#define ORD_IN_TRANSIT   2 /* 配送中（車輛已發車） */
#define ORD_DELIVERED    3 /* 已送達 */
#define ORD_FAILED       4 /* 配送失敗 */
#define ORD_CANCELLED    5 /* 已取消 */

/* 車輛狀態 */
#define VEH_IDLE         0 /* 閒置（站內空車） */
#define VEH_LOADING      1 /* 裝載中（站內裝貨，可繼續指派/取消） */
#define VEH_ON_DELIVERY  2 /* 配送中（外出執行任務） */
#define VEH_RETURNING    3 /* 返程中（任務結束待返站卸貨報到） */
#define VEH_MAINTENANCE  4 /* 維修中 */

/* 配送人員狀態 */
#define DRV_AVAILABLE    0 /* 空閒可派 */
#define DRV_ASSIGNED     1 /* 派駐車輛 */
#define DRV_ON_LEAVE     2 /* 休假停班 */

/* 貨物處置方式（供配送紀錄使用） */
#define CARGO_DISP_DELIVERED  0 /* 已簽收交付 */
#define CARGO_DISP_ON_VEHICLE 1 /* 失敗：隨車退回倉庫（不扣載重） */
#define CARGO_DISP_UNLOADED   2 /* 失敗：現場卸載/轉交處理（立即扣重） */

typedef enum {
    IN_OK = 0,
    IN_EMPTY,
    IN_OVERFLOW,
    IN_EOF,
    IN_INVALID
} InputStatus;

/* ================= 資料結構定義 ================= */

typedef struct {
    int id;
    char name[50];
    char phone[20];
    int status; /* 0:空閒可派 1:派駐車輛 2:休假停班 */
} Driver;

typedef struct {
    int id;
    char name[50];
    char phone[20];
    int zone;
    char address[100];
    double x;
    double y;
} Customer;

typedef struct {
    int id;
    char plate[20];
    char type[30];
    long max_load_g;
    long current_load_g;
    int zone;
    int driver_id; /* 關聯 Driver.id（0 代表尚未指派司機） */
    int status;
    double cur_x;
    double cur_y;
    int current_trip_id; /* 執行中/返程中的趟次編號（閒置/裝載/維修為 0） */
} Vehicle;

typedef struct {
    int id;
    int customer_id;
    char cargo_type[50];
    long weight_g;
    int priority;
    int created_hour;
    int deadline_hour;
    int status;
    int vehicle_id;
    int assigned_hour;
    int dispatch_hour;
    int cargo_on_vehicle;     /* 1: 貨物目前在 vehicle_id 車上; 0: 不在車上 */
    double dispatch_load_pct; /* 發車當時車輛載重率 (%) */
    int trip_id;              /* 所屬發車趟次編號（未發車為 0） */
} Order;

typedef struct {
    int record_id;
    int order_id;
    int vehicle_id;
    int driver_id;
    char driver_name[50];     /* 結案當下司機姓名快照 */
    double distance;
    double actual_hours;
    int elapsed_hours;
    double dispatch_load_pct; /* 該趟發車時車輛載重率 (%) */
    int is_success;
    int is_ontime;            /* 1: 準時, 0: 延遲, -1: 不適用（失敗） */
    int cargo_disposition;    /* 0/1/2 */
    int completed_hour;
    int trip_id;              /* 所屬發車趟次編號（同趟次共計 1 次載重率與取最大工時） */
    char note[100];
} DeliveryRecord;

typedef struct {
    Driver *drivers;
    size_t driver_count;
    size_t driver_cap;

    Customer *customers;
    size_t customer_count;
    size_t customer_cap;

    Vehicle *vehicles;
    size_t vehicle_count;
    size_t vehicle_cap;

    Order *orders;
    size_t order_count;
    size_t order_cap;

    DeliveryRecord *records;
    size_t record_count;
    size_t record_cap;

    int current_hour;
    int dirty; /* 1: 記憶體有尚未存檔變更 */
} AppData;

/* ================= 記憶體容器管理 ================= */

static void app_data_init(AppData *d) {
    memset(d, 0, sizeof(*d));
    d->current_hour = 8;
    d->dirty = 0;
}

static void app_data_free(AppData *d) {
    free(d->drivers);
    free(d->customers);
    free(d->vehicles);
    free(d->orders);
    free(d->records);
    memset(d, 0, sizeof(*d));
}

static void app_data_move(AppData *dst, AppData *src) {
    app_data_free(dst);
    *dst = *src;
    memset(src, 0, sizeof(*src));
}

static int ensure_driver_cap(AppData *d, size_t needed) {
    if (needed <= d->driver_cap) return 1;
    size_t nc = (d->driver_cap == 0) ? 16 : d->driver_cap;
    while (nc < needed) {
        if (nc > SIZE_MAX / 2 / sizeof(Driver)) return 0;
        nc *= 2;
    }
    Driver *p = (Driver *)realloc(d->drivers, nc * sizeof(Driver));
    if (p == NULL) return 0;
    d->drivers = p;
    d->driver_cap = nc;
    return 1;
}

static int ensure_customer_cap(AppData *d, size_t needed) {
    if (needed <= d->customer_cap) return 1;
    size_t nc = (d->customer_cap == 0) ? 16 : d->customer_cap;
    while (nc < needed) {
        if (nc > SIZE_MAX / 2 / sizeof(Customer)) return 0;
        nc *= 2;
    }
    Customer *p = (Customer *)realloc(d->customers, nc * sizeof(Customer));
    if (p == NULL) return 0;
    d->customers = p;
    d->customer_cap = nc;
    return 1;
}

static int ensure_vehicle_cap(AppData *d, size_t needed) {
    if (needed <= d->vehicle_cap) return 1;
    size_t nc = (d->vehicle_cap == 0) ? 16 : d->vehicle_cap;
    while (nc < needed) {
        if (nc > SIZE_MAX / 2 / sizeof(Vehicle)) return 0;
        nc *= 2;
    }
    Vehicle *p = (Vehicle *)realloc(d->vehicles, nc * sizeof(Vehicle));
    if (p == NULL) return 0;
    d->vehicles = p;
    d->vehicle_cap = nc;
    return 1;
}

static int ensure_order_cap(AppData *d, size_t needed) {
    if (needed <= d->order_cap) return 1;
    size_t nc = (d->order_cap == 0) ? 32 : d->order_cap;
    while (nc < needed) {
        if (nc > SIZE_MAX / 2 / sizeof(Order)) return 0;
        nc *= 2;
    }
    Order *p = (Order *)realloc(d->orders, nc * sizeof(Order));
    if (p == NULL) return 0;
    d->orders = p;
    d->order_cap = nc;
    return 1;
}

static int ensure_record_cap(AppData *d, size_t needed) {
    if (needed <= d->record_cap) return 1;
    size_t nc = (d->record_cap == 0) ? 32 : d->record_cap;
    while (nc < needed) {
        if (nc > SIZE_MAX / 2 / sizeof(DeliveryRecord)) return 0;
        nc *= 2;
    }
    DeliveryRecord *p = (DeliveryRecord *)realloc(d->records, nc * sizeof(DeliveryRecord));
    if (p == NULL) return 0;
    d->records = p;
    d->record_cap = nc;
    return 1;
}

/* ================= 字串、UTF-8 表格對齊與安全輸入工具 ================= */

static void safe_strcpy(char *dst, size_t dst_size, const char *src) {
    size_t i = 0;
    if (dst_size == 0) return;
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    while (i + 1 < dst_size && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* 計算 UTF-8 字串終端機顯示寬度（ASCII 算 1 格，中文等全形字元算 2 格） */
static int utf8_display_width(const char *s) {
    int width = 0;
    const unsigned char *p = (const unsigned char *)s;
    if (p == NULL) return 0;
    while (*p != '\0') {
        if (*p < 0x80) {
            width += 1;
            p += 1;
        } else if ((*p & 0xE0) == 0xC0) {
            width += 1;
            p += (p[1] != '\0') ? 2 : 1;
        } else if ((*p & 0xF0) == 0xE0) {
            width += 2;
            p += (p[1] != '\0' && p[2] != '\0') ? 3 : 1;
        } else if ((*p & 0xF8) == 0xF0) {
            width += 2;
            p += (p[1] != '\0' && p[2] != '\0' && p[3] != '\0') ? 4 : 1;
        } else {
            width += 1;
            p += 1;
        }
    }
    return width;
}

static void print_col(const char *s, int col_width) {
    const char *text = (s != NULL) ? s : "";
    printf("%s", text);
    for (int i = utf8_display_width(text); i < col_width; i++) putchar(' ');
    putchar(' '); /* 欄間固定留一格，內容剛好填滿欄寬時才不會錯位 */
}

static InputStatus finish_line(char *buf) {
    size_t len = strlen(buf);
    size_t start = 0;
    /* 去掉換行與頭尾空白，只打空白鍵等同沒輸入 */
    while (len > 0 && isspace((unsigned char)buf[len - 1])) {
        buf[--len] = '\0';
    }
    while (isspace((unsigned char)buf[start])) start++;
    if (start > 0) {
        len -= start;
        memmove(buf, buf + start, len + 1);
    }
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '|') buf[i] = '/';
    }
    return (len == 0) ? IN_EMPTY : IN_OK;
}

static InputStatus read_line_checked(char *buf, size_t size) {
    if (size == 0) return IN_INVALID;
#ifdef _WIN32
    /* Windows 主控台在 chcp 65001 下用 fgets 讀中文可能讀到空白，改讀寬字元轉 UTF-8 */
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (GetConsoleMode(h, &mode)) {
        wchar_t w[512];
        DWORD n = 0;
        fflush(stdout);
        buf[0] = '\0';
        if (!ReadConsoleW(h, w, 512, &n, NULL) || n == 0 || w[0] == 26) return IN_EOF;
        if (w[n - 1] != L'\n') {
            do {
                if (!ReadConsoleW(h, w, 512, &n, NULL) || n == 0) break;
            } while (w[n - 1] != L'\n');
            return IN_OVERFLOW;
        }
        while (n > 0 && (w[n - 1] == L'\n' || w[n - 1] == L'\r')) n--;
        if (n == 0) return IN_EMPTY;
        int len = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, buf, (int)size - 1, NULL, NULL);
        if (len <= 0) {
            buf[0] = '\0';
            return IN_OVERFLOW;
        }
        buf[len] = '\0';
        return finish_line(buf);
    }
#endif
    if (fgets(buf, (int)size, stdin) == NULL) {
        buf[0] = '\0';
        return IN_EOF;
    }

    size_t len = strlen(buf);
    int has_nl = (len > 0 && buf[len - 1] == '\n');
    if (!has_nl && !feof(stdin)) {
        int ch = getchar();
        if (ch != '\n' && ch != EOF) {
            while ((ch = getchar()) != '\n' && ch != EOF) {
                /* 清除過長殘留字元，避免污染下一欄位 */
            }
            buf[0] = '\0';
            return IN_OVERFLOW;
        }
    }

    return finish_line(buf);
}

static int parse_int_strict(const char *s, int min_v, int max_v, int *out) {
    if (s == NULL) return 0;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '\0') return 0;

    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE) return 0;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') return 0;
    if (v < (long)min_v || v > (long)max_v) return 0;

    *out = (int)v;
    return 1;
}

static int parse_long_strict(const char *s, long min_v, long max_v, long *out) {
    if (s == NULL) return 0;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '\0') return 0;

    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE) return 0;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') return 0;
    if (v < min_v || v > max_v) return 0;

    *out = v;
    return 1;
}

static int is_finite_double(double x) {
    return isfinite(x) != 0;
}

static int parse_double_strict(const char *s, double min_v, double max_v, double *out) {
    if (s == NULL) return 0;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '\0') return 0;

    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || errno == ERANGE || !is_finite_double(v)) return 0;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0') return 0;
    if (v < min_v || v > max_v) return 0;

    *out = v;
    return 1;
}

static InputStatus prompt_int(const char *prompt, int min_v, int max_v, int *out) {
    char buf[64];
    while (1) {
        printf("%s", prompt);
        InputStatus st = read_line_checked(buf, sizeof(buf));
        if (st == IN_EOF) return IN_EOF;
        if (st == IN_OVERFLOW) {
            printf("  [錯誤] 輸入過長，請重新輸入！\n");
            continue;
        }
        if (st == IN_OK && parse_int_strict(buf, min_v, max_v, out)) {
            return IN_OK;
        }
        printf("  [錯誤] 請輸入 %d ~ %d 之間的有效整數！\n", min_v, max_v);
    }
}

static InputStatus prompt_double(const char *prompt, double min_v, double max_v, double *out) {
    char buf[64];
    while (1) {
        printf("%s", prompt);
        InputStatus st = read_line_checked(buf, sizeof(buf));
        if (st == IN_EOF) return IN_EOF;
        if (st == IN_OVERFLOW) {
            printf("  [錯誤] 輸入過長，請重新輸入！\n");
            continue;
        }
        if (st == IN_OK && parse_double_strict(buf, min_v, max_v, out)) {
            return IN_OK;
        }
        printf("  [錯誤] 請輸入 %.3f ~ %.3f 之間的有限數值（不可含多餘文字或 NaN/Inf）！\n",
               min_v, max_v);
    }
}

static InputStatus prompt_string(const char *prompt, char *dest, size_t size, int allow_empty) {
    while (1) {
        printf("%s", prompt);
        InputStatus st = read_line_checked(dest, size);
        if (st == IN_EOF) return IN_EOF;
        if (st == IN_OVERFLOW) {
            printf("  [錯誤] 字串超過長度上限（最多 %lu 位元組），請縮短後重試！\n",
                   (unsigned long)(size - 1));
            continue;
        }
        if (st == IN_EMPTY) {
            if (allow_empty) return IN_EMPTY;
            printf("  [錯誤] 此欄位不可為空白！\n");
            continue;
        }
        return IN_OK;
    }
}

/* ================= 格式化與基本查詢 ================= */

static long kg_to_grams(double kg) {
    return (long)floor(kg * 1000.0 + 0.5);
}

static double grams_to_kg(long g) {
    return (double)g / 1000.0;
}

static void format_hour(int h, char *buf, size_t buf_size) {
    if (h < 0) {
        safe_strcpy(buf, buf_size, "無效時間");
        return;
    }
    int day = h / 24 + 1;
    int hr = h % 24;
    snprintf(buf, buf_size, "D%d %02d:00", day, hr);
}

static const char *zone_name(int z) {
    switch (z) {
        case ZONE_NORTH:   return "北區";
        case ZONE_CENTRAL: return "中區";
        case ZONE_SOUTH:   return "南區";
        case ZONE_ALL:     return "全區";
        default:           return "未知";
    }
}

static const char *priority_name(int p) {
    switch (p) {
        case PRIO_URGENT: return "緊急";
        case PRIO_HIGH:   return "高";
        case PRIO_NORMAL: return "一般";
        default:          return "未知";
    }
}

static const char *order_status_name(int s) {
    switch (s) {
        case ORD_PENDING:    return "待配送";
        case ORD_ASSIGNED:   return "已指派";
        case ORD_IN_TRANSIT: return "配送中";
        case ORD_DELIVERED:  return "已送達";
        case ORD_FAILED:     return "配送失敗";
        case ORD_CANCELLED:  return "已取消";
        default:             return "未知";
    }
}

static const char *vehicle_status_name(int s) {
    switch (s) {
        case VEH_IDLE:        return "閒置";
        case VEH_LOADING:     return "裝載中";
        case VEH_ON_DELIVERY: return "配送中";
        case VEH_RETURNING:   return "返程中";
        case VEH_MAINTENANCE: return "維修中";
        default:              return "未知";
    }
}

static const char *driver_status_name(int s) {
    switch (s) {
        case DRV_AVAILABLE: return "空閒可派";
        case DRV_ASSIGNED:  return "派駐車輛";
        case DRV_ON_LEAVE:  return "休假停班";
        default:            return "未知";
    }
}

static const char *disposition_name(int d) {
    switch (d) {
        case CARGO_DISP_DELIVERED:  return "已簽收交付";
        case CARGO_DISP_ON_VEHICLE: return "隨車退回倉庫";
        case CARGO_DISP_UNLOADED:   return "現場卸載處理";
        default:                    return "未知";
    }
}

static int is_zone_compatible(int v_zone, int c_zone) {
    return (v_zone == ZONE_ALL || v_zone == c_zone);
}

static double calc_distance(double x1, double y1, double x2, double y2) {
    double dx = x2 - x1;
    double dy = y2 - y1;
    return sqrt(dx * dx + dy * dy);
}

static int find_driver_index(const AppData *d, int id) {
    for (size_t i = 0; i < d->driver_count; i++) {
        if (d->drivers[i].id == id) return (int)i;
    }
    return -1;
}

static int find_customer_index(const AppData *d, int id) {
    for (size_t i = 0; i < d->customer_count; i++) {
        if (d->customers[i].id == id) return (int)i;
    }
    return -1;
}

static int find_vehicle_index(const AppData *d, int id) {
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].id == id) return (int)i;
    }
    return -1;
}

static int find_vehicle_by_driver(const AppData *d, int driver_id) {
    if (driver_id <= 0) return -1;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].driver_id == driver_id) return (int)i;
    }
    return -1;
}

static int find_order_index(const AppData *d, int id) {
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].id == id) return (int)i;
    }
    return -1;
}

static const char *vehicle_driver_name(const AppData *d, int driver_id) {
    if (driver_id <= 0) return "(未指派)";
    int idx = find_driver_index(d, driver_id);
    return (idx != -1) ? d->drivers[idx].name : "[無效司機]";
}

static int plate_in_use(const AppData *d, const char *plate, int skip_vid) {
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].id != skip_vid && strcmp(d->vehicles[i].plate, plate) == 0) {
            return 1;
        }
    }
    return 0;
}

static int next_driver_id(const AppData *d, int *out_id) {
    int max_id = 5000;
    for (size_t i = 0; i < d->driver_count; i++) {
        if (d->drivers[i].id > max_id) max_id = d->drivers[i].id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static int next_customer_id(const AppData *d, int *out_id) {
    int max_id = 1000;
    for (size_t i = 0; i < d->customer_count; i++) {
        if (d->customers[i].id > max_id) max_id = d->customers[i].id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static int next_vehicle_id(const AppData *d, int *out_id) {
    int max_id = 2000;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].id > max_id) max_id = d->vehicles[i].id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static int next_order_id(const AppData *d, int *out_id) {
    int max_id = 3000;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].id > max_id) max_id = d->orders[i].id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static int next_record_id(const AppData *d, int *out_id) {
    int max_id = 4000;
    for (size_t i = 0; i < d->record_count; i++) {
        if (d->records[i].record_id > max_id) max_id = d->records[i].record_id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static int next_trip_id(const AppData *d, int *out_id) {
    int max_id = 6000;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].current_trip_id > max_id) max_id = d->vehicles[i].current_trip_id;
    }
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].trip_id > max_id) max_id = d->orders[i].trip_id;
    }
    for (size_t i = 0; i < d->record_count; i++) {
        if (d->records[i].trip_id > max_id) max_id = d->records[i].trip_id;
    }
    if (max_id >= INT_MAX) return 0;
    *out_id = max_id + 1;
    return 1;
}

static size_t count_vehicle_orders_by_status(const AppData *d, int vid, int status) {
    size_t cnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].vehicle_id == vid && d->orders[i].status == status) {
            cnt++;
        }
    }
    return cnt;
}

static size_t count_vehicle_returned_cargo(const AppData *d, int vid) {
    size_t cnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].vehicle_id == vid &&
            d->orders[i].status == ORD_FAILED &&
            d->orders[i].cargo_on_vehicle == 1) {
            cnt++;
        }
    }
    return cnt;
}

/* ================= 完整關聯與一致性驗證（絕不靜默改資料） ================= */

static int validate_app_data(const AppData *d, int verbose) {
    int errors = 0;

    if (d->current_hour < 0) {
        if (verbose) printf("  [驗證錯誤] 系統時間不可為負數 (%d)。\n", d->current_hour);
        errors++;
    }

    /* 1. 驗證配送人員 */
    for (size_t i = 0; i < d->driver_count; i++) {
        const Driver *drv = &d->drivers[i];
        if (drv->id <= 0 || drv->name[0] == '\0' || drv->phone[0] == '\0' ||
            drv->status < DRV_AVAILABLE || drv->status > DRV_ON_LEAVE) {
            if (verbose) printf("  [驗證錯誤] 配送人員 #%d 資料欄位不合法。\n", drv->id);
            errors++;
        }
        for (size_t j = i + 1; j < d->driver_count; j++) {
            if (d->drivers[j].id == drv->id) {
                if (verbose) printf("  [驗證錯誤] 配送人員編號重複：#%d。\n", drv->id);
                errors++;
                break;
            }
        }
        size_t assigned_cars = 0;
        for (size_t v = 0; v < d->vehicle_count; v++) {
            if (d->vehicles[v].driver_id == drv->id) assigned_cars++;
        }
        if (assigned_cars > 1) {
            if (verbose) printf("  [驗證錯誤] 配送人員 #%d (%s) 同時指派給 %lu 輛車。\n",
                                drv->id, drv->name, (unsigned long)assigned_cars);
            errors++;
        }
        if (drv->status == DRV_ASSIGNED && assigned_cars != 1) {
            if (verbose) printf("  [驗證錯誤] 配送人員 #%d (%s) 標記為派駐中，但實際負責車輛數為 %lu。\n",
                                drv->id, drv->name, (unsigned long)assigned_cars);
            errors++;
        }
        if (drv->status != DRV_ASSIGNED && assigned_cars > 0) {
            if (verbose) printf("  [驗證錯誤] 配送人員 #%d (%s) 狀態為「%s」，卻仍綁定車輛。\n",
                                drv->id, drv->name, driver_status_name(drv->status));
            errors++;
        }
    }

    /* 2. 驗證客戶與重複編號 */
    for (size_t i = 0; i < d->customer_count; i++) {
        const Customer *c = &d->customers[i];
        if (c->id <= 0 || c->name[0] == '\0' || c->phone[0] == '\0' || c->address[0] == '\0' || c->zone < ZONE_NORTH || c->zone > ZONE_SOUTH ||
            !is_finite_double(c->x) || !is_finite_double(c->y) ||
            c->x < MIN_COORD || c->x > MAX_COORD || c->y < MIN_COORD || c->y > MAX_COORD) {
            if (verbose) printf("  [驗證錯誤] 客戶 #%d 資料欄位不合法。\n", c->id);
            errors++;
        }
        for (size_t j = i + 1; j < d->customer_count; j++) {
            if (d->customers[j].id == c->id) {
                if (verbose) printf("  [驗證錯誤] 客戶編號重複：#%d。\n", c->id);
                errors++;
                break;
            }
        }
    }

    /* 3. 驗證車輛、重複編號、重複車牌與司機外鍵 */
    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        if (v->id <= 0 || v->plate[0] == '\0' || v->type[0] == '\0' ||
            v->max_load_g < 1 || v->max_load_g > MAX_WEIGHT_G ||
            v->current_load_g < 0 || v->current_load_g > v->max_load_g ||
            v->zone < ZONE_NORTH || v->zone > ZONE_ALL ||
            v->driver_id < 0 ||
            v->status < VEH_IDLE || v->status > VEH_MAINTENANCE ||
            !is_finite_double(v->cur_x) || !is_finite_double(v->cur_y) ||
            v->cur_x < MIN_COORD || v->cur_x > MAX_COORD ||
            v->cur_y < MIN_COORD || v->cur_y > MAX_COORD ||
            v->current_trip_id < 0) {
            if (verbose) printf("  [驗證錯誤] 車輛 #%d 資料欄位不合法。\n", v->id);
            errors++;
        }
        if ((v->status == VEH_ON_DELIVERY || v->status == VEH_RETURNING) && v->current_trip_id <= 0) {
            if (verbose) printf("  [驗證錯誤] 外勤/返程車輛 #%d 缺少有效趟次編號。\n", v->id);
            errors++;
        }
        if ((v->status == VEH_IDLE || v->status == VEH_LOADING || v->status == VEH_MAINTENANCE) &&
            v->current_trip_id != 0) {
            if (verbose) printf("  [驗證錯誤] 非外勤車輛 #%d 不應帶有進行中趟次編號。\n", v->id);
            errors++;
        }
        if (v->driver_id > 0 && find_driver_index(d, v->driver_id) == -1) {
            if (verbose) printf("  [驗證錯誤] 車輛 #%d 參照不存在的配送人員 #%d。\n", v->id, v->driver_id);
            errors++;
        }
        if ((v->status == VEH_LOADING || v->status == VEH_ON_DELIVERY || v->status == VEH_RETURNING) &&
            v->driver_id == 0) {
            if (verbose) printf("  [驗證錯誤] 任務中車輛 #%d 不可沒有指派配送人員。\n", v->id);
            errors++;
        }
        for (size_t j = i + 1; j < d->vehicle_count; j++) {
            if (d->vehicles[j].id == v->id) {
                if (verbose) printf("  [驗證錯誤] 車輛編號重複：#%d。\n", v->id);
                errors++;
                break;
            }
            if (strcmp(d->vehicles[j].plate, v->plate) == 0) {
                if (verbose) printf("  [驗證錯誤] 車牌號碼重複：%s（車輛 #%d 與 #%d）。\n",
                                    v->plate, v->id, d->vehicles[j].id);
                errors++;
                break;
            }
            if (v->current_trip_id > 0 && d->vehicles[j].current_trip_id == v->current_trip_id) {
                if (verbose) printf("  [驗證錯誤] 進行中趟次編號重複：#%d（車輛 #%d 與 #%d）。\n",
                                    v->current_trip_id, v->id, d->vehicles[j].id);
                errors++;
                break;
            }
        }
    }

    /* 4. 驗證訂單欄位、時間序與外鍵關聯 */
    for (size_t i = 0; i < d->order_count; i++) {
        const Order *o = &d->orders[i];
        if (o->id <= 0 || o->cargo_type[0] == '\0' ||
            o->weight_g < 1 || o->weight_g > MAX_WEIGHT_G ||
            o->priority < PRIO_URGENT || o->priority > PRIO_NORMAL ||
            o->status < ORD_PENDING || o->status > ORD_CANCELLED ||
            o->created_hour < 0 || o->created_hour > d->current_hour ||
            o->deadline_hour < o->created_hour ||
            (o->cargo_on_vehicle != 0 && o->cargo_on_vehicle != 1) ||
            !is_finite_double(o->dispatch_load_pct) ||
            o->dispatch_load_pct < 0.0 || o->dispatch_load_pct > 100.01 ||
            o->trip_id < 0) {
            if (verbose) printf("  [驗證錯誤] 訂單 #%d 基本欄位或時間不合法。\n", o->id);
            errors++;
        }
        for (size_t j = i + 1; j < d->order_count; j++) {
            if (d->orders[j].id == o->id) {
                if (verbose) printf("  [驗證錯誤] 訂單編號重複：#%d。\n", o->id);
                errors++;
                break;
            }
        }

        int cidx = find_customer_index(d, o->customer_id);
        if (cidx == -1) {
            if (verbose) printf("  [驗證錯誤] 訂單 #%d 參照不存在的客戶 #%d。\n", o->id, o->customer_id);
            errors++;
        }

        if (o->status == ORD_PENDING || o->status == ORD_CANCELLED) {
            if (o->vehicle_id != 0 || o->cargo_on_vehicle != 0 || o->trip_id != 0) {
                if (verbose) printf("  [驗證錯誤] 訂單 #%d (%s) 不應綁定車輛、載貨或趟次。\n",
                                    o->id, order_status_name(o->status));
                errors++;
            }
        } else if (o->status == ORD_ASSIGNED || o->status == ORD_IN_TRANSIT) {
            int vidx = find_vehicle_index(d, o->vehicle_id);
            if (vidx == -1 || o->cargo_on_vehicle != 1) {
                if (verbose) printf("  [驗證錯誤] 訂單 #%d (%s) 缺少有效車輛或載貨標記異常。\n",
                                    o->id, order_status_name(o->status));
                errors++;
            } else if (cidx != -1 && !is_zone_compatible(d->vehicles[vidx].zone, d->customers[cidx].zone)) {
                if (verbose) printf("  [驗證錯誤] 訂單 #%d 與指派車輛 #%d 區域不相容。\n",
                                    o->id, o->vehicle_id);
                errors++;
            }
            if (o->assigned_hour < o->created_hour || o->assigned_hour > d->current_hour) {
                if (verbose) printf("  [驗證錯誤] 訂單 #%d 指派時間不合理。\n", o->id);
                errors++;
            }
            if (o->status == ORD_ASSIGNED && o->trip_id != 0) {
                if (verbose) printf("  [驗證錯誤] 未發車訂單 #%d 不應帶有趟次編號。\n", o->id);
                errors++;
            }
            if (o->status == ORD_IN_TRANSIT) {
                if (o->dispatch_hour < o->assigned_hour || o->dispatch_hour > d->current_hour ||
                    o->trip_id <= 0 || o->dispatch_load_pct <= 0.0) {
                    if (verbose) printf("  [驗證錯誤] 配送中訂單 #%d 發車時間、趟次或載重率不合法。\n", o->id);
                    errors++;
                }
            }
        } else if (o->status == ORD_DELIVERED) {
            if (o->cargo_on_vehicle != 0 || o->trip_id <= 0) {
                if (verbose) printf("  [驗證錯誤] 已送達訂單 #%d 載貨標記或趟次異常。\n", o->id);
                errors++;
            }
            if (o->vehicle_id != 0 && find_vehicle_index(d, o->vehicle_id) == -1) {
                if (verbose) printf("  [驗證錯誤] 已送達訂單 #%d 參照不存在的車輛 #%d。\n",
                                    o->id, o->vehicle_id);
                errors++;
            }
        } else if (o->status == ORD_FAILED) {
            if (o->trip_id <= 0) {
                if (verbose) printf("  [驗證錯誤] 配送失敗訂單 #%d 缺少有效趟次編號。\n", o->id);
                errors++;
            }
            if (o->cargo_on_vehicle == 1) {
                if (find_vehicle_index(d, o->vehicle_id) == -1) {
                    if (verbose) printf("  [驗證錯誤] 失敗留車訂單 #%d 參照不存在的車輛 #%d。\n",
                                        o->id, o->vehicle_id);
                    errors++;
                }
            } else if (o->vehicle_id != 0 && find_vehicle_index(d, o->vehicle_id) == -1) {
                if (verbose) printf("  [驗證錯誤] 失敗訂單 #%d 參照不存在的車輛 #%d。\n",
                                    o->id, o->vehicle_id);
                errors++;
            }
        }
    }

    /* 5. 驗證每台車輛的載重總和與狀態一致性 */
    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        long sum_g = 0;
        int overflow = 0;
        size_t n_assigned = 0, n_transit = 0, n_ret = 0;
        int first_transit_dispatch = -1;
        double first_transit_pct = -1.0;

        for (size_t j = 0; j < d->order_count; j++) {
            const Order *o = &d->orders[j];
            if (o->vehicle_id == v->id && o->cargo_on_vehicle == 1) {
                if (sum_g > LONG_MAX - o->weight_g) {
                    overflow = 1;
                } else {
                    sum_g += o->weight_g;
                }
                if (o->status == ORD_ASSIGNED) {
                    n_assigned++;
                } else if (o->status == ORD_IN_TRANSIT) {
                    n_transit++;
                    if (o->trip_id != v->current_trip_id) {
                        if (verbose) printf("  [驗證錯誤] 配送中訂單 #%d 趟次 (#%d) 與車輛 #%d 目前趟次 (#%d) 不符。\n",
                                            o->id, o->trip_id, v->id, v->current_trip_id);
                        errors++;
                    }
                    if (first_transit_dispatch == -1) {
                        first_transit_dispatch = o->dispatch_hour;
                        first_transit_pct = o->dispatch_load_pct;
                    } else if (o->dispatch_hour != first_transit_dispatch ||
                               fabs(o->dispatch_load_pct - first_transit_pct) > 0.01) {
                        if (verbose) printf("  [驗證錯誤] 車輛 #%d 同趟次訂單 #%d 發車時間或載重率不一致。\n",
                                            v->id, o->id);
                        errors++;
                    }
                } else if (o->status == ORD_FAILED) {
                    n_ret++;
                    if (o->trip_id != v->current_trip_id) {
                        if (verbose) printf("  [驗證錯誤] 失敗留車訂單 #%d 趟次 (#%d) 與車輛 #%d 目前趟次 (#%d) 不符。\n",
                                            o->id, o->trip_id, v->id, v->current_trip_id);
                        errors++;
                    }
                }
            }
        }

        if (overflow || sum_g != v->current_load_g || sum_g > v->max_load_g) {
            if (verbose) printf("  [驗證錯誤] 車輛 #%d 載重不一致（記錄 %.3f kg，實算 %.3f kg，上限 %.3f kg）。\n",
                                v->id, grams_to_kg(v->current_load_g),
                                grams_to_kg(sum_g), grams_to_kg(v->max_load_g));
            errors++;
        }

        if (v->status == VEH_IDLE && (n_assigned > 0 || n_transit > 0 || n_ret > 0 || v->current_load_g != 0)) {
            if (verbose) printf("  [驗證錯誤] 閒置車輛 #%d 不應帶有訂單或載重。\n", v->id);
            errors++;
        } else if (v->status == VEH_LOADING && (n_assigned == 0 || n_transit > 0 || n_ret > 0)) {
            if (verbose) printf("  [驗證錯誤] 裝載中車輛 #%d 必須有已指派訂單且無配送中/退貨。\n", v->id);
            errors++;
        } else if (v->status == VEH_ON_DELIVERY && (n_transit == 0 || n_assigned > 0)) {
            if (verbose) printf("  [驗證錯誤] 配送中車輛 #%d 必須有配送中訂單且不可混有未發車訂單。\n", v->id);
            errors++;
        } else if (v->status == VEH_RETURNING && (n_assigned > 0 || n_transit > 0)) {
            if (verbose) printf("  [驗證錯誤] 返程中車輛 #%d 不可仍有未完成之指派或配送中訂單。\n", v->id);
            errors++;
        } else if (v->status == VEH_MAINTENANCE && (n_assigned > 0 || n_transit > 0 || n_ret > 0 || v->current_load_g != 0)) {
            if (verbose) printf("  [驗證錯誤] 維修中車輛 #%d 不應帶有訂單或載重。\n", v->id);
            errors++;
        }
    }

    /* 6. 驗證配送紀錄外鍵與欄位 */
    for (size_t i = 0; i < d->record_count; i++) {
        const DeliveryRecord *r = &d->records[i];
        if (r->record_id <= 0 || r->trip_id <= 0 || r->driver_name[0] == '\0' ||
            !is_finite_double(r->distance) || r->distance <= 0.0 ||
            !is_finite_double(r->actual_hours) || r->actual_hours <= 0.0 ||
            !is_finite_double(r->dispatch_load_pct) || r->dispatch_load_pct <= 0.0 || r->dispatch_load_pct > 100.01 ||
            r->elapsed_hours < 0 ||
            r->completed_hour < 0 || r->completed_hour > d->current_hour ||
            (r->is_success != 0 && r->is_success != 1)) {
            if (verbose) printf("  [驗證錯誤] 配送紀錄 #%d 數值、趟次或時間欄位不合法。\n", r->record_id);
            errors++;
        }
        if (r->is_success == 1 && ((r->is_ontime != 0 && r->is_ontime != 1) || r->cargo_disposition != CARGO_DISP_DELIVERED)) {
            if (verbose) printf("  [驗證錯誤] 成功配送紀錄 #%d 狀態欄位不合法。\n", r->record_id);
            errors++;
        }
        if (r->is_success == 0 && (r->is_ontime != -1 ||
            (r->cargo_disposition != CARGO_DISP_ON_VEHICLE && r->cargo_disposition != CARGO_DISP_UNLOADED))) {
            if (verbose) printf("  [驗證錯誤] 失敗配送紀錄 #%d 狀態欄位不合法。\n", r->record_id);
            errors++;
        }
        if (find_order_index(d, r->order_id) == -1) {
            if (verbose) printf("  [驗證錯誤] 配送紀錄 #%d 參照不存在的訂單 #%d。\n", r->record_id, r->order_id);
            errors++;
        }
        if (find_vehicle_index(d, r->vehicle_id) == -1) {
            if (verbose) printf("  [驗證錯誤] 配送紀錄 #%d 參照不存在的車輛 #%d。\n", r->record_id, r->vehicle_id);
            errors++;
        }
        if (find_driver_index(d, r->driver_id) == -1) {
            if (verbose) printf("  [驗證錯誤] 配送紀錄 #%d 參照不存在的配送人員 #%d。\n", r->record_id, r->driver_id);
            errors++;
        }
        for (size_t j = i + 1; j < d->record_count; j++) {
            const DeliveryRecord *r2 = &d->records[j];
            if (r2->record_id == r->record_id) {
                if (verbose) printf("  [驗證錯誤] 配送紀錄編號重複：#%d。\n", r->record_id);
                errors++;
                break;
            }
            if (r->trip_id > 0 && r2->trip_id == r->trip_id) {
                if (r2->vehicle_id != r->vehicle_id || r2->driver_id != r->driver_id ||
                    fabs(r2->dispatch_load_pct - r->dispatch_load_pct) > 0.01) {
                    if (verbose) printf("  [驗證錯誤] 同趟次 #%d 之配送紀錄 (#%d 與 #%d) 車輛、司機或發車載重率不一致。\n",
                                        r->trip_id, r->record_id, r2->record_id);
                    errors++;
                }
            }
        }
        /* 若該紀錄屬於某車進行中之趟次，核對車輛、司機與進行中訂單載重率一致 */
        for (size_t v = 0; v < d->vehicle_count; v++) {
            if (d->vehicles[v].current_trip_id > 0 && d->vehicles[v].current_trip_id == r->trip_id) {
                if (r->vehicle_id != d->vehicles[v].id || r->driver_id != d->vehicles[v].driver_id) {
                    if (verbose) printf("  [驗證錯誤] 進行中趟次 #%d 之紀錄 #%d 與車輛 #%d 綁定不符。\n",
                                        r->trip_id, r->record_id, d->vehicles[v].id);
                    errors++;
                }
            }
        }
    }

    return errors;
}

/* ================= 模組 6：單一版本化安全存檔與交易式載入 ================= */

static int split_pipe_fields(char *line, char *fields[], int max_fields) {
    int count = 0;
    char *p = line;
    while (count < max_fields) {
        fields[count++] = p;
        char *bar = strchr(p, '|');
        if (bar == NULL) return count;
        *bar = '\0';
        p = bar + 1;
    }
    return -1; /* 欄位數過多 */
}

static int file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (fp != NULL) {
        fclose(fp);
        return 1;
    }
    return 0;
}

static int safe_replace_file(const char *tmp_path, const char *target_path) {
    char bak_path[256];
    snprintf(bak_path, sizeof(bak_path), "%s.bak", target_path);

    int had_target = file_exists(target_path);
    if (had_target) {
        remove(bak_path);
        if (rename(target_path, bak_path) != 0) {
            return 0;
        }
    }

    if (rename(tmp_path, target_path) != 0) {
        if (had_target) {
            rename(bak_path, target_path);
        }
        return 0;
    }

    remove(bak_path); /* 新檔已就位，舊備份（含復原用過的）一併清掉 */
    return 1;
}

static int save_app_data(const AppData *d, const char *filename) {
    int err_cnt = validate_app_data(d, 1);
    if (err_cnt > 0) {
        printf("\n[存檔中止] 偵測到 %d 項資料一致性錯誤，為避免覆寫損毀檔案已中止存檔！\n", err_cnt);
        return 0;
    }

    char tmp_path[256];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", filename);

    FILE *fp = fopen(tmp_path, "w");
    if (fp == NULL) {
        printf("\n[存檔失敗] 無法建立暫存檔 %s。\n", tmp_path);
        return 0;
    }

    int ok = 1;
    if (fprintf(fp, "%s\n", SAVE_HEADER_V4) < 0) ok = 0;
    if (ok && fprintf(fp, "STATE|%d\n", d->current_hour) < 0) ok = 0;

    if (ok && fprintf(fp, "DRIVERS|%lu\n", (unsigned long)d->driver_count) < 0) ok = 0;
    for (size_t i = 0; ok && i < d->driver_count; i++) {
        const Driver *drv = &d->drivers[i];
        if (fprintf(fp, "D|%d|%s|%s|%d\n",
                    drv->id, drv->name, drv->phone, drv->status) < 0) {
            ok = 0;
        }
    }

    if (ok && fprintf(fp, "CUSTOMERS|%lu\n", (unsigned long)d->customer_count) < 0) ok = 0;
    for (size_t i = 0; ok && i < d->customer_count; i++) {
        const Customer *c = &d->customers[i];
        if (fprintf(fp, "C|%d|%s|%s|%d|%s|%.4f|%.4f\n",
                    c->id, c->name, c->phone, c->zone, c->address, c->x, c->y) < 0) {
            ok = 0;
        }
    }

    if (ok && fprintf(fp, "VEHICLES|%lu\n", (unsigned long)d->vehicle_count) < 0) ok = 0;
    for (size_t i = 0; ok && i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        if (fprintf(fp, "V|%d|%s|%s|%ld|%ld|%d|%d|%d|%.4f|%.4f|%d\n",
                    v->id, v->plate, v->type, v->max_load_g, v->current_load_g,
                    v->zone, v->driver_id, v->status, v->cur_x, v->cur_y,
                    v->current_trip_id) < 0) {
            ok = 0;
        }
    }

    if (ok && fprintf(fp, "ORDERS|%lu\n", (unsigned long)d->order_count) < 0) ok = 0;
    for (size_t i = 0; ok && i < d->order_count; i++) {
        const Order *o = &d->orders[i];
        if (fprintf(fp, "O|%d|%d|%s|%ld|%d|%d|%d|%d|%d|%d|%d|%d|%.2f|%d\n",
                    o->id, o->customer_id, o->cargo_type, o->weight_g,
                    o->priority, o->created_hour, o->deadline_hour,
                    o->status, o->vehicle_id, o->assigned_hour,
                    o->dispatch_hour, o->cargo_on_vehicle,
                    o->dispatch_load_pct, o->trip_id) < 0) {
            ok = 0;
        }
    }

    if (ok && fprintf(fp, "RECORDS|%lu\n", (unsigned long)d->record_count) < 0) ok = 0;
    for (size_t i = 0; ok && i < d->record_count; i++) {
        const DeliveryRecord *r = &d->records[i];
        const char *note_out = (r->note[0] != '\0') ? r->note : "-";
        if (fprintf(fp, "R|%d|%d|%d|%d|%s|%.4f|%.4f|%d|%.2f|%d|%d|%d|%d|%d|%s\n",
                    r->record_id, r->order_id, r->vehicle_id, r->driver_id,
                    r->driver_name, r->distance, r->actual_hours, r->elapsed_hours,
                    r->dispatch_load_pct, r->is_success, r->is_ontime,
                    r->cargo_disposition, r->completed_hour, r->trip_id, note_out) < 0) {
            ok = 0;
        }
    }

    if (ok && fprintf(fp, "%s\n", SAVE_FOOTER_V4) < 0) ok = 0;
    if (ok && fflush(fp) != 0) ok = 0;
    if (ferror(fp)) ok = 0;
    if (fclose(fp) != 0) ok = 0;

    if (!ok) {
        remove(tmp_path);
        printf("\n[存檔失敗] 寫入暫存檔過程發生 I/O 錯誤，已保留原有存檔。\n");
        return 0;
    }

    if (!safe_replace_file(tmp_path, filename)) {
        remove(tmp_path);
        printf("\n[存檔失敗] 替換目標檔案 %s 失敗，已保留原有存檔。\n", filename);
        return 0;
    }

    printf("\n[系統] 所有資料已安全儲存至 %s（司機:%lu, 客戶:%lu, 車輛:%lu, 訂單:%lu, 紀錄:%lu）。\n",
           filename,
           (unsigned long)d->driver_count, (unsigned long)d->customer_count,
           (unsigned long)d->vehicle_count, (unsigned long)d->order_count,
           (unsigned long)d->record_count);
    return 1;
}

static int read_file_line(FILE *fp, char *buf, size_t size) {
    if (fgets(buf, (int)size, fp) == NULL) return 0;
    size_t len = strlen(buf);
    if (len > 0 && buf[len - 1] != '\n' && !feof(fp)) {
        return 0;
    }
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    return 1;
}

static int load_app_data(AppData *target, const char *filename) {
    FILE *fp = fopen(filename, "r");
    if (fp == NULL) {
        return 0;
    }

    AppData temp;
    app_data_init(&temp);
    char line[512];
    char *f[18];
    int ok = 1;
    long sec_cnt = 0;

    /* Header */
    if (!read_file_line(fp, line, sizeof(line)) || strcmp(line, SAVE_HEADER_V4) != 0) ok = 0;

    /* STATE */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "STATE") != 0 ||
            !parse_int_strict(f[1], 0, INT_MAX, &temp.current_hour)) {
            ok = 0;
        }
    }

    /* DRIVERS */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "DRIVERS") != 0 ||
            !parse_long_strict(f[1], 0, 1000000L, &sec_cnt)) {
            ok = 0;
        }
    }
    for (long i = 0; ok && i < sec_cnt; i++) {
        Driver drv;
        memset(&drv, 0, sizeof(drv));
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 5) != 5 ||
            strcmp(f[0], "D") != 0 ||
            !parse_int_strict(f[1], 1, INT_MAX, &drv.id) ||
            !parse_int_strict(f[4], DRV_AVAILABLE, DRV_ON_LEAVE, &drv.status) ||
            !ensure_driver_cap(&temp, temp.driver_count + 1)) {
            ok = 0;
        } else {
            safe_strcpy(drv.name, sizeof(drv.name), f[2]);
            safe_strcpy(drv.phone, sizeof(drv.phone), f[3]);
            temp.drivers[temp.driver_count++] = drv;
        }
    }

    /* CUSTOMERS */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "CUSTOMERS") != 0 ||
            !parse_long_strict(f[1], 0, 1000000L, &sec_cnt)) {
            ok = 0;
        }
    }
    for (long i = 0; ok && i < sec_cnt; i++) {
        Customer c;
        memset(&c, 0, sizeof(c));
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 8) != 8 ||
            strcmp(f[0], "C") != 0 ||
            !parse_int_strict(f[1], 1, INT_MAX, &c.id) ||
            !parse_int_strict(f[4], ZONE_NORTH, ZONE_SOUTH, &c.zone) ||
            !parse_double_strict(f[6], MIN_COORD, MAX_COORD, &c.x) ||
            !parse_double_strict(f[7], MIN_COORD, MAX_COORD, &c.y) ||
            !ensure_customer_cap(&temp, temp.customer_count + 1)) {
            ok = 0;
        } else {
            safe_strcpy(c.name, sizeof(c.name), f[2]);
            safe_strcpy(c.phone, sizeof(c.phone), f[3]);
            safe_strcpy(c.address, sizeof(c.address), f[5]);
            temp.customers[temp.customer_count++] = c;
        }
    }

    /* VEHICLES */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "VEHICLES") != 0 ||
            !parse_long_strict(f[1], 0, 1000000L, &sec_cnt)) {
            ok = 0;
        }
    }
    for (long i = 0; ok && i < sec_cnt; i++) {
        Vehicle v;
        memset(&v, 0, sizeof(v));
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 12) != 12 ||
            strcmp(f[0], "V") != 0 ||
            !parse_int_strict(f[1], 1, INT_MAX, &v.id) ||
            !parse_long_strict(f[4], 1, MAX_WEIGHT_G, &v.max_load_g) ||
            !parse_long_strict(f[5], 0, MAX_WEIGHT_G, &v.current_load_g) ||
            !parse_int_strict(f[6], ZONE_NORTH, ZONE_ALL, &v.zone) ||
            !parse_int_strict(f[7], 0, INT_MAX, &v.driver_id) ||
            !parse_int_strict(f[8], VEH_IDLE, VEH_MAINTENANCE, &v.status) ||
            !parse_double_strict(f[9], MIN_COORD, MAX_COORD, &v.cur_x) ||
            !parse_double_strict(f[10], MIN_COORD, MAX_COORD, &v.cur_y) ||
            !parse_int_strict(f[11], 0, INT_MAX, &v.current_trip_id) ||
            !ensure_vehicle_cap(&temp, temp.vehicle_count + 1)) {
            ok = 0;
        } else {
            safe_strcpy(v.plate, sizeof(v.plate), f[2]);
            safe_strcpy(v.type, sizeof(v.type), f[3]);
            temp.vehicles[temp.vehicle_count++] = v;
        }
    }

    /* ORDERS */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "ORDERS") != 0 ||
            !parse_long_strict(f[1], 0, 1000000L, &sec_cnt)) {
            ok = 0;
        }
    }
    for (long i = 0; ok && i < sec_cnt; i++) {
        Order o;
        memset(&o, 0, sizeof(o));
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 15) != 15 ||
            strcmp(f[0], "O") != 0 ||
            !parse_int_strict(f[1], 1, INT_MAX, &o.id) ||
            !parse_int_strict(f[2], 1, INT_MAX, &o.customer_id) ||
            !parse_long_strict(f[4], 1, MAX_WEIGHT_G, &o.weight_g) ||
            !parse_int_strict(f[5], PRIO_URGENT, PRIO_NORMAL, &o.priority) ||
            !parse_int_strict(f[6], 0, INT_MAX, &o.created_hour) ||
            !parse_int_strict(f[7], 0, INT_MAX, &o.deadline_hour) ||
            !parse_int_strict(f[8], ORD_PENDING, ORD_CANCELLED, &o.status) ||
            !parse_int_strict(f[9], 0, INT_MAX, &o.vehicle_id) ||
            !parse_int_strict(f[10], 0, INT_MAX, &o.assigned_hour) ||
            !parse_int_strict(f[11], 0, INT_MAX, &o.dispatch_hour) ||
            !parse_int_strict(f[12], 0, 1, &o.cargo_on_vehicle) ||
            !parse_double_strict(f[13], 0.0, 100.01, &o.dispatch_load_pct) ||
            !parse_int_strict(f[14], 0, INT_MAX, &o.trip_id) ||
            !ensure_order_cap(&temp, temp.order_count + 1)) {
            ok = 0;
        } else {
            safe_strcpy(o.cargo_type, sizeof(o.cargo_type), f[3]);
            temp.orders[temp.order_count++] = o;
        }
    }

    /* RECORDS */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 2) != 2 ||
            strcmp(f[0], "RECORDS") != 0 ||
            !parse_long_strict(f[1], 0, 1000000L, &sec_cnt)) {
            ok = 0;
        }
    }
    for (long i = 0; ok && i < sec_cnt; i++) {
        DeliveryRecord r;
        memset(&r, 0, sizeof(r));
        if (!read_file_line(fp, line, sizeof(line)) ||
            split_pipe_fields(line, f, 16) != 16 ||
            strcmp(f[0], "R") != 0 ||
            !parse_int_strict(f[1], 1, INT_MAX, &r.record_id) ||
            !parse_int_strict(f[2], 1, INT_MAX, &r.order_id) ||
            !parse_int_strict(f[3], 1, INT_MAX, &r.vehicle_id) ||
            !parse_int_strict(f[4], 1, INT_MAX, &r.driver_id) ||
            !parse_double_strict(f[6], 0.0001, 100000.0, &r.distance) ||
            !parse_double_strict(f[7], 0.0001, 10000.0, &r.actual_hours) ||
            !parse_int_strict(f[8], 0, INT_MAX, &r.elapsed_hours) ||
            !parse_double_strict(f[9], 0.01, 100.01, &r.dispatch_load_pct) ||
            !parse_int_strict(f[10], 0, 1, &r.is_success) ||
            !parse_int_strict(f[11], -1, 1, &r.is_ontime) ||
            !parse_int_strict(f[12], CARGO_DISP_DELIVERED, CARGO_DISP_UNLOADED, &r.cargo_disposition) ||
            !parse_int_strict(f[13], 0, INT_MAX, &r.completed_hour) ||
            !parse_int_strict(f[14], 1, INT_MAX, &r.trip_id) ||
            !ensure_record_cap(&temp, temp.record_count + 1)) {
            ok = 0;
        } else {
            safe_strcpy(r.driver_name, sizeof(r.driver_name), f[5]);
            safe_strcpy(r.note, sizeof(r.note), f[15]);
            temp.records[temp.record_count++] = r;
        }
    }

    /* Footer */
    if (ok) {
        if (!read_file_line(fp, line, sizeof(line)) || strcmp(line, SAVE_FOOTER_V4) != 0) {
            ok = 0;
        }
    }

    fclose(fp);

    if (!ok) {
        printf("  [載入失敗] 檔案 %s 格式損毀或版本不相容，已保留目前記憶體資料。\n", filename);
        app_data_free(&temp);
        return 0;
    }

    int err_cnt = validate_app_data(&temp, 1);
    if (err_cnt > 0) {
        printf("  [載入拒絕] 檔案 %s 共有 %d 項關聯或數值錯誤，已保留目前記憶體資料。\n",
               filename, err_cnt);
        app_data_free(&temp);
        return 0;
    }

    temp.dirty = 0;
    app_data_move(target, &temp);
    return 1;
}

/* ================= 集中派單與結案核心邏輯 ================= */

static int validate_assign_order(const AppData *d, int oidx, int vidx, int verbose) {
    if (oidx < 0 || (size_t)oidx >= d->order_count) {
        if (verbose) printf("  [錯誤] 查無此訂單。\n");
        return 0;
    }
    if (vidx < 0 || (size_t)vidx >= d->vehicle_count) {
        if (verbose) printf("  [錯誤] 查無此車輛。\n");
        return 0;
    }

    const Order *o = &d->orders[oidx];
    const Vehicle *v = &d->vehicles[vidx];

    if (o->status != ORD_PENDING) {
        if (verbose) printf("  [拒絕] 訂單 #%d 目前狀態為「%s」，僅「待配送」可指派。\n",
                            o->id, order_status_name(o->status));
        return 0;
    }

    int cidx = find_customer_index(d, o->customer_id);
    if (cidx == -1) {
        if (verbose) printf("  [拒絕] 關聯錯誤：訂單 #%d 找不到對應客戶 #%d！\n",
                            o->id, o->customer_id);
        return 0;
    }

    if (v->status != VEH_IDLE && v->status != VEH_LOADING) {
        if (verbose) printf("  [拒絕] 車輛 #%d 目前狀態為「%s」，僅「閒置」或「裝載中」可接單！\n",
                            v->id, vehicle_status_name(v->status));
        return 0;
    }

    int didx = (v->driver_id > 0) ? find_driver_index(d, v->driver_id) : -1;
    if (didx == -1 || d->drivers[didx].status != DRV_ASSIGNED) {
        if (verbose) printf("  [拒絕] 車輛 #%d 尚未指派有效配送人員，無法接單！\n", v->id);
        return 0;
    }

    int czone = d->customers[cidx].zone;
    if (!is_zone_compatible(v->zone, czone)) {
        if (verbose) printf("  [拒絕] 區域不符！訂單屬「%s」，車輛 #%d 僅負責「%s」。\n",
                            zone_name(czone), v->id, zone_name(v->zone));
        return 0;
    }

    if (v->current_load_g > LONG_MAX - o->weight_g ||
        v->current_load_g + o->weight_g > v->max_load_g) {
        if (verbose) printf("  [拒絕] 超過最大載重！目前 %.3f + 訂單 %.3f > 上限 %.3f kg。\n",
                            grams_to_kg(v->current_load_g),
                            grams_to_kg(o->weight_g),
                            grams_to_kg(v->max_load_g));
        return 0;
    }

    return 1;
}

static void apply_assign_order(AppData *d, int oidx, int vidx) {
    Order *o = &d->orders[oidx];
    Vehicle *v = &d->vehicles[vidx];

    o->vehicle_id = v->id;
    o->status = ORD_ASSIGNED;
    o->assigned_hour = d->current_hour;
    o->dispatch_hour = 0;
    o->cargo_on_vehicle = 1;
    o->dispatch_load_pct = 0.0;
    o->trip_id = 0;

    v->current_load_g += o->weight_g;
    v->status = VEH_LOADING;
    d->dirty = 1;
}

static int apply_unassign_order(AppData *d, int oidx, int verbose) {
    Order *o = &d->orders[oidx];
    if (o->status != ORD_ASSIGNED) {
        if (verbose) printf("  [拒絕] 僅「已指派（未發車）」的訂單可取消指派；目前狀態為「%s」。\n",
                            order_status_name(o->status));
        return 0;
    }

    int vid = o->vehicle_id;
    int vidx = find_vehicle_index(d, vid);
    if (vidx == -1 || d->vehicles[vidx].status != VEH_LOADING) {
        if (verbose) printf("  [錯誤] 原指派車輛狀態異常，無法取消指派。\n");
        return 0;
    }

    Vehicle *v = &d->vehicles[vidx];
    o->status = ORD_PENDING;
    o->vehicle_id = 0;
    o->assigned_hour = 0;
    o->dispatch_hour = 0;
    o->cargo_on_vehicle = 0;
    o->dispatch_load_pct = 0.0;
    o->trip_id = 0;

    v->current_load_g -= o->weight_g;
    if (v->current_load_g < 0) v->current_load_g = 0;

    if (count_vehicle_orders_by_status(d, vid, ORD_ASSIGNED) == 0 &&
        count_vehicle_returned_cargo(d, vid) == 0) {
        v->status = VEH_IDLE;
        v->cur_x = 0.0;
        v->cur_y = 0.0;
    }
    d->dirty = 1;
    return 1;
}

static InputStatus record_delivery_result(AppData *d, int oidx, int is_success) {
    Order *o = &d->orders[oidx];
    if (o->status != ORD_IN_TRANSIT) {
        printf("  [拒絕] 僅「配送中（已發車）」的訂單可回報配送結果！目前狀態：%s\n",
               order_status_name(o->status));
        return IN_OK;
    }

    int vidx = find_vehicle_index(d, o->vehicle_id);
    int cidx = find_customer_index(d, o->customer_id);
    if (vidx == -1 || cidx == -1) {
        printf("  [錯誤] 關聯異常：找不到指派車輛或客戶資料，操作已中止。\n");
        return IN_OK;
    }
    int didx = find_driver_index(d, d->vehicles[vidx].driver_id);
    if (didx == -1) {
        printf("  [錯誤] 關聯異常：車輛 #%d 缺少有效配送人員，操作已中止。\n", d->vehicles[vidx].id);
        return IN_OK;
    }
    if (d->vehicles[vidx].status != VEH_ON_DELIVERY) {
        printf("  [錯誤] 車輛 #%d 目前並非「配送中」狀態，無法結案。\n", d->vehicles[vidx].id);
        return IN_OK;
    }
    if (d->current_hour < o->dispatch_hour) {
        printf("  [錯誤] 系統時間早於發車時間，無法結案。\n");
        return IN_OK;
    }

    /* 先確保配送紀錄可成功分配記憶體與編號，失敗絕不更動訂單 */
    int new_rec_id = 0;
    if (!next_record_id(d, &new_rec_id) || !ensure_record_cap(d, d->record_count + 1)) {
        printf("  [錯誤] 無法擴充配送紀錄容量或編號已達上限，操作已中止，未修改任何資料！\n");
        return IN_OK;
    }

    Vehicle *v = &d->vehicles[vidx];
    const Customer *c = &d->customers[cidx];
    const Driver *drv = &d->drivers[didx];

    int disposition = CARGO_DISP_DELIVERED;
    if (!is_success) {
        printf("  請選擇失敗貨物處置方式：\n");
        printf("    1. 貨物留於車上，隨車退回倉庫（維持車上載重，返站後卸除）\n");
        printf("    2. 貨物已現場卸載／轉交暫存點（立即扣除車上載重）\n");
        if (prompt_int("  請輸入 (1/2)：", 1, 2, &disposition) == IN_EOF) return IN_EOF;
    }

    double ref_dist = calc_distance(v->cur_x, v->cur_y, c->x, c->y);
    if (ref_dist < 0.01) ref_dist = 0.5;
    printf("  參考本段距離（車輛目前位置 (%.2f, %.2f) 至客戶 (%.2f, %.2f)）：%.2f km\n",
           v->cur_x, v->cur_y, c->x, c->y, ref_dist);

    double dist = 0.0;
    if (prompt_double("  請輸入實際配送距離 (km，輸入 0 套用參考距離)：", 0.0, 50000.0, &dist) == IN_EOF) {
        return IN_EOF;
    }
    if (dist == 0.0) dist = ref_dist;
    if (dist < 0.01) dist = 0.01;

    /* 詢問式推進模擬時間，避免強制修改造成其他車輛無預警逾期 */
    int base_elapsed = d->current_hour - o->dispatch_hour;
    int target_hour = d->current_hour;
    double actual_h = 0.0;
    while (1) {
        double max_now = (double)base_elapsed + 0.99;
        printf("  目前發車至現在系統跨時：%d 小時（不推進時間容許上限 %.2f hr）\n",
               base_elapsed, max_now);
        if (prompt_double("  請輸入自發車起至本單結案之累計作業耗時 (小時，0.01~72，輸入 0 取消回報)：",
                          0.0, 72.0, &actual_h) == IN_EOF) {
            return IN_EOF;
        }
        if (actual_h == 0.0) {
            printf("  [提示] 已取消回報，未變更任何資料。\n");
            return IN_OK;
        }
        if (actual_h < 0.01) {
            printf("  [錯誤] 實際作業耗時至少需 0.01 小時！\n");
            continue;
        }
        if (actual_h <= max_now) {
            target_hour = d->current_hour;
            break;
        }

        int add_need = (int)ceil(actual_h);
        if (o->dispatch_hour > INT_MAX - add_need) {
            printf("  [錯誤] 系統時間數值即將溢位，請縮短耗時。\n");
            continue;
        }
        int needed_h = o->dispatch_hour + add_need;
        char t_need[32];
        format_hour(needed_h, t_need, sizeof(t_need));
        printf("  [提示] 依此耗時，系統時間至少需推進至 %s（可能影響其他在途訂單期限判定）。\n",
               t_need);
        int adv = 0;
        if (prompt_int("  是否將系統時間推進至此時刻並繼續？(1:是 0:否，重新輸入)：",
                       0, 1, &adv) == IN_EOF) {
            return IN_EOF;
        }
        if (adv == 1) {
            target_hour = needed_h;
            break;
        }
    }

    char note[100];
    InputStatus nst;
    if (is_success) {
        nst = prompt_string("  請輸入簽收備註（直接按 Enter 填入「本人簽收」）：", note, sizeof(note), 1);
        if (nst == IN_EOF) return IN_EOF;
        if (nst == IN_EMPTY) safe_strcpy(note, sizeof(note), "本人簽收");
    } else {
        nst = prompt_string("  請輸入配送失敗原因（例如 收件人不在/地址錯誤）：", note, sizeof(note), 0);
        if (nst == IN_EOF) return IN_EOF;
    }

    /* 全部輸入與檢核通過，開始原子化更新記憶體狀態 */
    d->current_hour = target_hour;
    int elapsed_h = d->current_hour - o->dispatch_hour;
    int completed_h = d->current_hour;

    v->cur_x = c->x;
    v->cur_y = c->y;

    if (is_success) {
        o->status = ORD_DELIVERED;
        o->cargo_on_vehicle = 0;
        v->current_load_g -= o->weight_g;
        if (v->current_load_g < 0) v->current_load_g = 0;
    } else {
        o->status = ORD_FAILED;
        if (disposition == CARGO_DISP_ON_VEHICLE) {
            o->cargo_on_vehicle = 1;
        } else {
            o->cargo_on_vehicle = 0;
            v->current_load_g -= o->weight_g;
            if (v->current_load_g < 0) v->current_load_g = 0;
        }
    }

    if (count_vehicle_orders_by_status(d, v->id, ORD_IN_TRANSIT) == 0) {
        v->status = VEH_RETURNING;
    }

    DeliveryRecord r;
    memset(&r, 0, sizeof(r));
    r.record_id = new_rec_id;
    r.order_id = o->id;
    r.vehicle_id = v->id;
    r.driver_id = drv->id;
    safe_strcpy(r.driver_name, sizeof(r.driver_name), drv->name);
    r.distance = dist;
    r.actual_hours = actual_h;
    r.elapsed_hours = elapsed_h;
    r.dispatch_load_pct = (o->dispatch_load_pct > 0.0) ? o->dispatch_load_pct : 1.0;
    r.is_success = is_success;
    r.is_ontime = is_success ? (completed_h <= o->deadline_hour ? 1 : 0) : -1;
    r.cargo_disposition = disposition;
    r.completed_hour = completed_h;
    r.trip_id = o->trip_id;
    safe_strcpy(r.note, sizeof(r.note), note);
    d->records[d->record_count++] = r;
    d->dirty = 1;

    char tbuf[32];
    format_hour(completed_h, tbuf, sizeof(tbuf));
    printf("  [成功] 訂單 #%d 已更新為「%s」，結案時間 %s（%s），貨物處置：%s。\n",
           o->id, order_status_name(o->status), tbuf,
           (r.is_ontime == 1 ? "準時" : (r.is_ontime == 0 ? "延遲" : "不適用")),
           disposition_name(disposition));
    printf("         車輛 #%d 目前位置 (%.2f, %.2f)，載重 %.3f / %.3f kg，狀態：%s。\n",
           v->id, v->cur_x, v->cur_y,
           grams_to_kg(v->current_load_g), grams_to_kg(v->max_load_g),
           vehicle_status_name(v->status));
    return IN_OK;
}

/* ================= 模組 1：客戶與訂單資料管理 ================= */

static void list_customers(const AppData *d) {
    printf("\n==================== 客戶清單（共 %lu 筆）====================\n",
           (unsigned long)d->customer_count);
    if (d->customer_count == 0) {
        printf("  （目前無客戶資料）\n");
        return;
    }
    print_col("編號", 6);
    print_col("姓名", 12);
    print_col("電話", 13);
    print_col("區域", 6);
    print_col("座標(km)", 17);
    printf("地址\n");
    printf("--------------------------------------------------------------------------------\n");
    for (size_t i = 0; i < d->customer_count; i++) {
        const Customer *c = &d->customers[i];
        char id_s[16], coord_s[32];
        snprintf(id_s, sizeof(id_s), "%d", c->id);
        snprintf(coord_s, sizeof(coord_s), "(%6.2f,%6.2f)", c->x, c->y);
        print_col(id_s, 6);
        print_col(c->name, 12);
        print_col(c->phone, 13);
        print_col(zone_name(c->zone), 6);
        print_col(coord_s, 17);
        printf("%s\n", c->address);
    }
}

static InputStatus add_customer(AppData *d) {
    int new_id = 0;
    if (!next_customer_id(d, &new_id) || !ensure_customer_cap(d, d->customer_count + 1)) {
        printf("  [錯誤] 記憶體不足或客戶編號已達上限！\n");
        return IN_OK;
    }

    Customer c;
    memset(&c, 0, sizeof(c));
    c.id = new_id;
    printf("\n--- 新增客戶（編號自動產生：#%d）---\n", c.id);
    if (prompt_string("客戶姓名：", c.name, sizeof(c.name), 0) == IN_EOF) return IN_EOF;
    if (prompt_string("聯絡電話：", c.phone, sizeof(c.phone), 0) == IN_EOF) return IN_EOF;
    if (prompt_int("配送區域 (1:北區 2:中區 3:南區)：", 1, 3, &c.zone) == IN_EOF) return IN_EOF;
    if (prompt_string("詳細配送地址：", c.address, sizeof(c.address), 0) == IN_EOF) return IN_EOF;
    if (prompt_double("位置座標 X (km，相對物流中心 0,0)：", MIN_COORD, MAX_COORD, &c.x) == IN_EOF) return IN_EOF;
    if (prompt_double("位置座標 Y (km，相對物流中心 0,0)：", MIN_COORD, MAX_COORD, &c.y) == IN_EOF) return IN_EOF;

    d->customers[d->customer_count++] = c;
    d->dirty = 1;
    printf("  [成功] 已新增客戶 #%d %s（%s）。\n", c.id, c.name, zone_name(c.zone));
    return IN_OK;
}

static void print_order_header(void) {
    print_col("單號", 6);
    print_col("客戶", 6);
    print_col("姓名", 10);
    print_col("區域", 6);
    print_col("貨物種類", 12);
    print_col("重量(kg)", 10);
    print_col("優先", 6);
    print_col("期限", 10);
    print_col("狀態", 10);
    printf("車輛/在車\n");
    printf("-------------------------------------------------------------------------------------------------\n");
}

static void print_order_row(const AppData *d, const Order *o) {
    int cidx = find_customer_index(d, o->customer_id);
    const char *cname = (cidx != -1) ? d->customers[cidx].name : "[無效客戶]";
    const char *czone = (cidx != -1) ? zone_name(d->customers[cidx].zone) : "-";
    char id_s[16], cid_s[16], w_s[24], tbuf[32];
    snprintf(id_s, sizeof(id_s), "%d", o->id);
    snprintf(cid_s, sizeof(cid_s), "%d", o->customer_id);
    snprintf(w_s, sizeof(w_s), "%9.3f", grams_to_kg(o->weight_g));
    format_hour(o->deadline_hour, tbuf, sizeof(tbuf));

    print_col(id_s, 6);
    print_col(cid_s, 6);
    print_col(cname, 10);
    print_col(czone, 6);
    print_col(o->cargo_type, 12);
    print_col(w_s, 10);
    print_col(priority_name(o->priority), 6);
    print_col(tbuf, 10);
    print_col(order_status_name(o->status), 10);
    if (o->vehicle_id > 0) {
        printf("#%d%s\n", o->vehicle_id, o->cargo_on_vehicle ? "(在車)" : "");
    } else {
        printf("-\n");
    }
}

static InputStatus add_order(AppData *d) {
    if (d->customer_count == 0) {
        printf("  [錯誤] 請先新增客戶資料再建立訂單！\n");
        return IN_OK;
    }
    int new_id = 0;
    if (!next_order_id(d, &new_id) || !ensure_order_cap(d, d->order_count + 1)) {
        printf("  [錯誤] 記憶體不足或訂單編號已達上限！\n");
        return IN_OK;
    }

    list_customers(d);
    int cid = 0;
    if (prompt_int("\n請輸入客戶編號：", 1, INT_MAX, &cid) == IN_EOF) return IN_EOF;
    if (find_customer_index(d, cid) == -1) {
        printf("  [錯誤] 查無客戶編號 #%d！\n", cid);
        return IN_OK;
    }

    Order o;
    memset(&o, 0, sizeof(o));
    o.id = new_id;
    o.customer_id = cid;
    printf("--- 新增訂單（編號自動產生：#%d）---\n", o.id);
    if (prompt_string("貨物種類（如 一般件/冷鏈生鮮/易碎品/家電）：",
                      o.cargo_type, sizeof(o.cargo_type), 0) == IN_EOF) return IN_EOF;

    double w_kg = 0.0;
    if (prompt_double("貨物重量 (kg，最小 0.001 kg，最大 50000 kg)：", 0.001, MAX_WEIGHT_KG, &w_kg) == IN_EOF) {
        return IN_EOF;
    }
    o.weight_g = kg_to_grams(w_kg);
    if (o.weight_g < 1) o.weight_g = 1;

    if (prompt_int("優先程度 (1:緊急 2:高 3:一般)：", 1, 3, &o.priority) == IN_EOF) return IN_EOF;

    int hrs = 0;
    if (prompt_int("配送期限（從現在起幾小時內須送達，1 ~ 720）：", 1, MAX_STEP_HOURS, &hrs) == IN_EOF) {
        return IN_EOF;
    }
    if (d->current_hour > INT_MAX - hrs) {
        printf("  [錯誤] 系統時間即將溢位，無法設定此期限。\n");
        return IN_OK;
    }

    o.created_hour = d->current_hour;
    o.deadline_hour = d->current_hour + hrs;
    o.status = ORD_PENDING;
    o.vehicle_id = 0;
    o.assigned_hour = 0;
    o.dispatch_hour = 0;
    o.cargo_on_vehicle = 0;
    o.dispatch_load_pct = 0.0;
    o.trip_id = 0;

    d->orders[d->order_count++] = o;
    d->dirty = 1;
    char tbuf[32];
    format_hour(o.deadline_hour, tbuf, sizeof(tbuf));
    printf("  [成功] 已建立訂單 #%d（%.3f kg），截止時間：%s。\n",
           o.id, grams_to_kg(o.weight_g), tbuf);
    return IN_OK;
}

static InputStatus query_orders(const AppData *d) {
    printf("\n--- 查詢訂單 ---\n");
    printf("1. 顯示全部訂單\n");
    printf("2. 依訂單編號查詢\n");
    printf("3. 依客戶編號查詢\n");
    printf("4. 依訂單狀態篩選\n");
    int opt = 0;
    if (prompt_int("請選擇 (1~4)：", 1, 4, &opt) == IN_EOF) return IN_EOF;

    size_t found = 0;
    if (opt == 1) {
        printf("\n==================== 全部訂單（共 %lu 筆）====================\n",
               (unsigned long)d->order_count);
        print_order_header();
        for (size_t i = 0; i < d->order_count; i++) {
            print_order_row(d, &d->orders[i]);
            found++;
        }
    } else if (opt == 2) {
        int oid = 0;
        if (prompt_int("請輸入訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
        int idx = find_order_index(d, oid);
        if (idx != -1) {
            print_order_header();
            print_order_row(d, &d->orders[idx]);
            found = 1;
        }
    } else if (opt == 3) {
        int cid = 0;
        if (prompt_int("請輸入客戶編號：", 1, INT_MAX, &cid) == IN_EOF) return IN_EOF;
        print_order_header();
        for (size_t i = 0; i < d->order_count; i++) {
            if (d->orders[i].customer_id == cid) {
                print_order_row(d, &d->orders[i]);
                found++;
            }
        }
    } else if (opt == 4) {
        int st = 0;
        if (prompt_int("請輸入狀態 (0:待配送 1:已指派 2:配送中 3:已送達 4:配送失敗 5:已取消)：",
                       ORD_PENDING, ORD_CANCELLED, &st) == IN_EOF) return IN_EOF;
        print_order_header();
        for (size_t i = 0; i < d->order_count; i++) {
            if (d->orders[i].status == st) {
                print_order_row(d, &d->orders[i]);
                found++;
            }
        }
    }
    if (found == 0) printf("  （查無符合條件的訂單）\n");
    return IN_OK;
}

static InputStatus modify_order(AppData *d) {
    int oid = 0;
    if (prompt_int("\n請輸入欲修改的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    int idx = find_order_index(d, oid);
    if (idx == -1) {
        printf("  [錯誤] 查無此訂單！\n");
        return IN_OK;
    }
    if (d->orders[idx].status != ORD_PENDING) {
        printf("  [拒絕] 僅「待配送」訂單允許修改，目前狀態為「%s」。\n",
               order_status_name(d->orders[idx].status));
        return IN_OK;
    }

    Order *o = &d->orders[idx];
    int changed = 0;
    int rejected = 0;
    printf("目前貨物：%s，重量：%.3f kg，優先度：%s\n",
           o->cargo_type, grams_to_kg(o->weight_g), priority_name(o->priority));

    char buf[50];
    InputStatus st = prompt_string("新貨物種類（直接按 Enter 維持原值）：", buf, sizeof(buf), 1);
    if (st == IN_EOF) return IN_EOF;
    if (st == IN_OK) {
        safe_strcpy(o->cargo_type, sizeof(o->cargo_type), buf);
        changed = 1;
    }

    double w_kg = 0.0;
    if (prompt_double("新重量 kg（輸入 0 維持原值，或 0.001 ~ 50000）：", 0.0, MAX_WEIGHT_KG, &w_kg) == IN_EOF) {
        return IN_EOF;
    }
    if (w_kg > 0.0) {
        if (w_kg < 0.001) {
            printf("  [拒絕] 重量低於最小單位 0.001 kg，維持原值。\n");
            rejected = 1;
        } else {
            o->weight_g = kg_to_grams(w_kg);
            changed = 1;
        }
    }

    int p = 0;
    if (prompt_int("新優先度 (1:緊急 2:高 3:一般，0 維持原值)：", 0, 3, &p) == IN_EOF) return IN_EOF;
    if (p >= 1 && p <= 3) {
        o->priority = p;
        changed = 1;
    }

    int add_h = 0;
    if (prompt_int("延長配送期限小時數（0 不變，最多延長 720 小時）：", 0, MAX_STEP_HOURS, &add_h) == IN_EOF) {
        return IN_EOF;
    }
    if (add_h > 0) {
        if (o->deadline_hour <= INT_MAX - add_h) {
            o->deadline_hour += add_h;
            changed = 1;
        } else {
            printf("  [拒絕] 期限接近整數上限，維持原值。\n");
            rejected = 1;
        }
    }

    if (changed) {
        d->dirty = 1;
        printf("  [完成] 訂單 #%d 已更新%s。\n", oid, rejected ? "（部分被拒絕欄位維持原值）" : "");
    } else {
        printf("  [提示] 訂單 #%d 未變更任何欄位。\n", oid);
    }
    return IN_OK;
}

static InputStatus cancel_order(AppData *d) {
    int oid = 0;
    if (prompt_int("\n請輸入欲取消的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    int idx = find_order_index(d, oid);
    if (idx == -1) {
        printf("  [錯誤] 查無此訂單！\n");
        return IN_OK;
    }

    Order *o = &d->orders[idx];
    if (o->status == ORD_PENDING) {
        o->status = ORD_CANCELLED;
        d->dirty = 1;
        printf("  [成功] 訂單 #%d 已取消。\n", oid);
    } else if (o->status == ORD_ASSIGNED) {
        if (apply_unassign_order(d, idx, 1)) {
            o->status = ORD_CANCELLED;
            d->dirty = 1;
            printf("  [成功] 訂單 #%d 已卸貨取消指派並標記為「已取消」。\n", oid);
        }
    } else if (o->status == ORD_FAILED) {
        if (o->cargo_on_vehicle == 1) {
            printf("  [拒絕] 失敗訂單 #%d 貨物仍在車輛 #%d 上，請先執行車輛返站卸貨後再取消。\n",
                   oid, o->vehicle_id);
        } else {
            o->status = ORD_CANCELLED;
            o->vehicle_id = 0;
            o->assigned_hour = 0;
            o->dispatch_hour = 0;
            o->dispatch_load_pct = 0.0;
            o->trip_id = 0;
            d->dirty = 1;
            printf("  [成功] 失敗訂單 #%d 已結案取消。\n", oid);
        }
    } else {
        printf("  [拒絕] 訂單狀態為「%s」，不可取消。\n", order_status_name(o->status));
    }
    return IN_OK;
}

static InputStatus update_order_status_menu(AppData *d) {
    int oid = 0;
    if (prompt_int("\n請輸入欲更新狀態的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    int idx = find_order_index(d, oid);
    if (idx == -1) {
        printf("  [錯誤] 查無此訂單！\n");
        return IN_OK;
    }

    Order *o = &d->orders[idx];
    printf("訂單 #%d 目前狀態：%s\n", oid, order_status_name(o->status));
    if (o->status == ORD_IN_TRANSIT) {
        int c = 0;
        if (prompt_int("請選擇配送結果 (1:已送達 0:配送失敗)：", 0, 1, &c) == IN_EOF) return IN_EOF;
        return record_delivery_result(d, idx, c);
    } else if (o->status == ORD_FAILED) {
        if (o->cargo_on_vehicle == 1) {
            printf("  [拒絕] 此失敗訂單貨物仍在車輛 #%d 上，請先於選單 3 執行車輛返站卸貨！\n",
                   o->vehicle_id);
            return IN_OK;
        }
        int c = 0;
        if (prompt_int("是否將此失敗訂單重設為「待配送」重新安排？(1:是 0:否)：", 0, 1, &c) == IN_EOF) {
            return IN_EOF;
        }
        if (c == 1) {
            o->status = ORD_PENDING;
            o->vehicle_id = 0;
            o->assigned_hour = 0;
            o->dispatch_hour = 0;
            o->dispatch_load_pct = 0.0;
            o->trip_id = 0;
            d->dirty = 1;
            printf("  [成功] 訂單 #%d 已重設為「待配送」。\n", oid);
        }
    } else {
        printf("  [提示] 「待配送」請透過指派流程；「已指派」請執行車輛發車；「已送達/已取消」不可變更。\n");
    }
    return IN_OK;
}

/* ================= 模組 2：配送車輛與人員管理 ================= */

static void list_drivers(const AppData *d, int only_available) {
    printf("\n==================== %s ====================\n",
           only_available ? "空閒可派駐配送人員清單" : "全部配送人員清單");
    print_col("編號", 6);
    print_col("姓名", 12);
    print_col("聯絡電話", 14);
    print_col("狀態", 10);
    printf("負責車輛\n");
    printf("-------------------------------------------------------------\n");
    size_t shown = 0;
    for (size_t i = 0; i < d->driver_count; i++) {
        const Driver *drv = &d->drivers[i];
        if (only_available && drv->status != DRV_AVAILABLE) continue;
        char id_s[16];
        snprintf(id_s, sizeof(id_s), "%d", drv->id);
        int vidx = find_vehicle_by_driver(d, drv->id);
        print_col(id_s, 6);
        print_col(drv->name, 12);
        print_col(drv->phone, 14);
        print_col(driver_status_name(drv->status), 10);
        if (vidx != -1) {
            printf("#%d (%s)\n", d->vehicles[vidx].id, d->vehicles[vidx].plate);
        } else {
            printf("-\n");
        }
        shown++;
    }
    if (shown == 0) printf("  （目前無符合條件的配送人員）\n");
}

static InputStatus add_driver(AppData *d) {
    int new_id = 0;
    if (!next_driver_id(d, &new_id) || !ensure_driver_cap(d, d->driver_count + 1)) {
        printf("  [錯誤] 記憶體不足或配送人員編號已達上限！\n");
        return IN_OK;
    }

    Driver drv;
    memset(&drv, 0, sizeof(drv));
    drv.id = new_id;
    drv.status = DRV_AVAILABLE;
    printf("\n--- 新增配送人員（員工編號自動產生：#%d）---\n", drv.id);
    if (prompt_string("配送人員姓名：", drv.name, sizeof(drv.name), 0) == IN_EOF) return IN_EOF;
    if (prompt_string("聯絡電話：", drv.phone, sizeof(drv.phone), 0) == IN_EOF) return IN_EOF;

    d->drivers[d->driver_count++] = drv;
    d->dirty = 1;
    printf("  [成功] 已新增配送人員 #%d %s（狀態：空閒可派）。\n", drv.id, drv.name);
    return IN_OK;
}

static InputStatus modify_driver(AppData *d) {
    list_drivers(d, 0);
    if (d->driver_count == 0) return IN_OK;

    int did = 0;
    if (prompt_int("\n請輸入欲修改的配送人員編號：", 1, INT_MAX, &did) == IN_EOF) return IN_EOF;
    int idx = find_driver_index(d, did);
    if (idx == -1) {
        printf("  [錯誤] 查無此配送人員！\n");
        return IN_OK;
    }

    Driver *drv = &d->drivers[idx];
    int changed = 0;
    int rejected = 0;
    char buf[50];

    InputStatus st = prompt_string("新姓名（直接按 Enter 維持原值）：", buf, sizeof(buf), 1);
    if (st == IN_EOF) return IN_EOF;
    if (st == IN_OK) {
        safe_strcpy(drv->name, sizeof(drv->name), buf);
        changed = 1;
    }

    /* 緩衝區要跟電話欄位一樣大，過長才會被擋下，而不是默默截斷 */
    char phone_buf[sizeof(drv->phone)];
    st = prompt_string("新聯絡電話（直接按 Enter 維持原值）：", phone_buf, sizeof(phone_buf), 1);
    if (st == IN_EOF) return IN_EOF;
    if (st == IN_OK) {
        safe_strcpy(drv->phone, sizeof(drv->phone), phone_buf);
        changed = 1;
    }

    printf("目前人員狀態：%s\n", driver_status_name(drv->status));
    int new_st = 0;
    if (prompt_int("調整狀態 (0:空閒可派 2:休假停班，-1 維持原值)：", -1, 2, &new_st) == IN_EOF) {
        return IN_EOF;
    }
    if (new_st == DRV_AVAILABLE || new_st == DRV_ON_LEAVE) {
        if (drv->status == DRV_ASSIGNED) {
            int vidx = find_vehicle_by_driver(d, drv->id);
            printf("  [拒絕] 此人員正派駐於車輛 #%d，請先於「車輛指派/解除人員」解除綁定後再切換！\n",
                   (vidx != -1) ? d->vehicles[vidx].id : 0);
            rejected = 1;
        } else if (drv->status != new_st) {
            drv->status = new_st;
            changed = 1;
        }
    } else if (new_st == DRV_ASSIGNED) {
        printf("  [提示] 「派駐車輛」狀態會於指派車輛時自動切換。\n");
    }

    if (changed) {
        d->dirty = 1;
        printf("  [完成] 配送人員 #%d 資料已更新%s。\n", did, rejected ? "（部分被拒絕欄位維持原值）" : "");
    } else {
        printf("  [提示] 配送人員 #%d 未變更任何欄位。\n", did);
    }
    return IN_OK;
}

static void print_vehicles(const AppData *d, int only_assignable) {
    printf("\n==================== %s ====================\n",
           only_assignable ? "可接單車輛清單（閒置/裝載中且有司機）" : "全部配送車輛清單");
    print_col("編號", 6);
    print_col("車牌", 10);
    print_col("類型", 10);
    print_col("目前/最大載重(kg)", 19);
    print_col("使用率", 7);
    print_col("區域", 6);
    print_col("配送人員", 14);
    print_col("狀態", 8);
    printf("目前座標\n");
    printf("----------------------------------------------------------------------------------------------------------\n");
    size_t shown = 0;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        int didx = (v->driver_id > 0) ? find_driver_index(d, v->driver_id) : -1;
        int has_driver = (didx != -1 && d->drivers[didx].status == DRV_ASSIGNED);
        if (only_assignable &&
            ((v->status != VEH_IDLE && v->status != VEH_LOADING) ||
             v->current_load_g >= v->max_load_g || !has_driver)) {
            continue;
        }
        double util = (v->max_load_g > 0) ? ((double)v->current_load_g / (double)v->max_load_g * 100.0) : 0.0;
        char id_s[16], load_s[32], util_s[16], drv_s[64];
        snprintf(id_s, sizeof(id_s), "%d", v->id);
        snprintf(load_s, sizeof(load_s), "%7.3f / %-7.3f",
                 grams_to_kg(v->current_load_g), grams_to_kg(v->max_load_g));
        snprintf(util_s, sizeof(util_s), "%5.1f%%", util);
        if (v->driver_id > 0) {
            snprintf(drv_s, sizeof(drv_s), "#%d %s", v->driver_id, vehicle_driver_name(d, v->driver_id));
        } else {
            safe_strcpy(drv_s, sizeof(drv_s), "(未指派)");
        }

        print_col(id_s, 6);
        print_col(v->plate, 10);
        print_col(v->type, 10);
        print_col(load_s, 19);
        print_col(util_s, 7);
        print_col(zone_name(v->zone), 6);
        print_col(drv_s, 14);
        print_col(vehicle_status_name(v->status), 8);
        printf("(%6.2f,%6.2f)\n", v->cur_x, v->cur_y);
        shown++;
    }
    if (shown == 0) printf("  （目前無符合條件的車輛）\n");
}

static InputStatus add_vehicle(AppData *d) {
    int new_id = 0;
    if (!next_vehicle_id(d, &new_id) || !ensure_vehicle_cap(d, d->vehicle_count + 1)) {
        printf("  [錯誤] 記憶體不足或車輛編號已達上限！\n");
        return IN_OK;
    }

    Vehicle v;
    memset(&v, 0, sizeof(v));
    v.id = new_id;
    printf("\n--- 新增配送車輛（編號自動產生：#%d）---\n", v.id);
    while (1) {
        if (prompt_string("車牌號碼（如 KAA-1001）：", v.plate, sizeof(v.plate), 0) == IN_EOF) return IN_EOF;
        if (!plate_in_use(d, v.plate, v.id)) break;
        printf("  [錯誤] 車牌 %s 已存在！\n", v.plate);
    }
    if (prompt_string("車輛類型（如 機車/小貨車/冷鏈貨車/大貨車）：", v.type, sizeof(v.type), 0) == IN_EOF) return IN_EOF;

    double ml_kg = 0.0;
    if (prompt_double("最大載重 (kg，最小 0.001，最大 50000)：", 0.001, MAX_WEIGHT_KG, &ml_kg) == IN_EOF) {
        return IN_EOF;
    }
    v.max_load_g = kg_to_grams(ml_kg);
    if (v.max_load_g < 1) v.max_load_g = 1;

    if (prompt_int("負責區域 (1:北區 2:中區 3:南區 4:全區)：", 1, 4, &v.zone) == IN_EOF) return IN_EOF;

    list_drivers(d, 1);
    int did = 0;
    while (1) {
        if (prompt_int("請輸入要派駐的配送人員編號（輸入 0 暫不指派）：", 0, INT_MAX, &did) == IN_EOF) {
            return IN_EOF;
        }
        if (did == 0) break;
        int didx = find_driver_index(d, did);
        if (didx == -1) {
            printf("  [錯誤] 查無配送人員編號 #%d！\n", did);
        } else if (d->drivers[didx].status != DRV_AVAILABLE) {
            printf("  [錯誤] 配送人員 #%d (%s) 目前狀態為「%s」，不可重複派駐！\n",
                   did, d->drivers[didx].name, driver_status_name(d->drivers[didx].status));
        } else {
            d->drivers[didx].status = DRV_ASSIGNED;
            break;
        }
    }

    v.driver_id = did;
    v.current_load_g = 0;
    v.status = VEH_IDLE;
    v.cur_x = 0.0;
    v.cur_y = 0.0;

    d->vehicles[d->vehicle_count++] = v;
    d->dirty = 1;
    printf("  [成功] 已新增車輛 #%d (%s)，最大載重 %.3f kg，駕駛：%s。\n",
           v.id, v.plate, grams_to_kg(v.max_load_g), vehicle_driver_name(d, v.driver_id));
    return IN_OK;
}

static InputStatus modify_vehicle(AppData *d) {
    print_vehicles(d, 0);
    if (d->vehicle_count == 0) return IN_OK;

    int vid = 0;
    if (prompt_int("\n請輸入欲修改的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int idx = find_vehicle_index(d, vid);
    if (idx == -1) {
        printf("  [錯誤] 查無此車輛！\n");
        return IN_OK;
    }

    Vehicle *v = &d->vehicles[idx];
    int changed = 0;
    int rejected = 0;
    char buf[30];

    InputStatus st = prompt_string("新車型（直接按 Enter 維持原值）：", buf, sizeof(buf), 1);
    if (st == IN_EOF) return IN_EOF;
    if (st == IN_OK) {
        safe_strcpy(v->type, sizeof(v->type), buf);
        changed = 1;
    }

    double ml_kg = 0.0;
    if (prompt_double("新最大載重 kg（輸入 0 維持原值）：", 0.0, MAX_WEIGHT_KG, &ml_kg) == IN_EOF) {
        return IN_EOF;
    }
    if (ml_kg > 0.0) {
        if (ml_kg < 0.001) {
            printf("  [拒絕] 最大載重低於最小單位 0.001 kg！\n");
            rejected = 1;
        } else {
            long ml_g = kg_to_grams(ml_kg);
            if (ml_g < v->current_load_g) {
                printf("  [拒絕] 新最大載重不可低於目前載重 (%.3f kg)！\n",
                       grams_to_kg(v->current_load_g));
                rejected = 1;
            } else {
                v->max_load_g = ml_g;
                changed = 1;
            }
        }
    }

    int z = 0;
    if (prompt_int("新負責區域 (1:北區 2:中區 3:南區 4:全區，0 維持原值)：", 0, 4, &z) == IN_EOF) {
        return IN_EOF;
    }
    if (z >= 1 && z <= 4) {
        int conflict = 0;
        for (size_t i = 0; i < d->order_count; i++) {
            const Order *o = &d->orders[i];
            if (o->vehicle_id == v->id && (o->status == ORD_ASSIGNED || o->status == ORD_IN_TRANSIT)) {
                int cidx = find_customer_index(d, o->customer_id);
                if (cidx != -1 && !is_zone_compatible(z, d->customers[cidx].zone)) {
                    conflict = 1;
                    break;
                }
            }
        }
        if (conflict) {
            printf("  [拒絕] 車上已有其他區域的指派/配送中訂單，不可變更負責區域！\n");
            rejected = 1;
        } else {
            v->zone = z;
            changed = 1;
        }
    }

    if (changed) {
        d->dirty = 1;
        printf("  [完成] 車輛 #%d 資料已更新%s。\n", vid, rejected ? "（部分被拒絕欄位維持原值）" : "");
    } else {
        printf("  [提示] 車輛 #%d 未變更任何欄位。\n", vid);
    }
    return IN_OK;
}

static InputStatus assign_driver_to_vehicle(AppData *d) {
    print_vehicles(d, 0);
    if (d->vehicle_count == 0) return IN_OK;

    int vid = 0;
    if (prompt_int("\n請輸入欲變更配送人員的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int vidx = find_vehicle_index(d, vid);
    if (vidx == -1) {
        printf("  [錯誤] 查無此車輛！\n");
        return IN_OK;
    }

    Vehicle *v = &d->vehicles[vidx];
    if (v->status == VEH_ON_DELIVERY || v->status == VEH_RETURNING) {
        printf("  [拒絕] 車輛正在外勤中（%s），請待返站後再更換駕駛員。\n",
               vehicle_status_name(v->status));
        return IN_OK;
    }

    list_drivers(d, 1);
    printf("車輛 #%d 目前配送人員：%s\n", vid, vehicle_driver_name(d, v->driver_id));
    int new_did = 0;
    if (prompt_int("請輸入新配送人員編號（輸入 0 解除現有指派）：", 0, INT_MAX, &new_did) == IN_EOF) {
        return IN_EOF;
    }

    if (new_did == v->driver_id) {
        printf("  [提示] 配送人員未變更。\n");
        return IN_OK;
    }

    if (new_did == 0) {
        if (v->status == VEH_LOADING) {
            printf("  [拒絕] 車輛處於「裝載中」，請先取消訂單指派或直接改派其他司機！\n");
            return IN_OK;
        }
        if (v->driver_id > 0) {
            int old_didx = find_driver_index(d, v->driver_id);
            if (old_didx != -1) d->drivers[old_didx].status = DRV_AVAILABLE;
            v->driver_id = 0;
            d->dirty = 1;
        }
        printf("  [成功] 已解除車輛 #%d 的配送人員指派。\n", vid);
        return IN_OK;
    }

    int new_didx = find_driver_index(d, new_did);
    if (new_didx == -1) {
        printf("  [錯誤] 查無配送人員編號 #%d！\n", new_did);
        return IN_OK;
    }
    if (d->drivers[new_didx].status != DRV_AVAILABLE) {
        printf("  [拒絕] 配送人員 #%d (%s) 目前狀態為「%s」，不可指派！\n",
               new_did, d->drivers[new_didx].name, driver_status_name(d->drivers[new_didx].status));
        return IN_OK;
    }

    if (v->driver_id > 0) {
        int old_didx = find_driver_index(d, v->driver_id);
        if (old_didx != -1) d->drivers[old_didx].status = DRV_AVAILABLE;
    }
    v->driver_id = new_did;
    d->drivers[new_didx].status = DRV_ASSIGNED;
    d->dirty = 1;
    printf("  [成功] 車輛 #%d 已派駐配送人員 #%d %s。\n", vid, new_did, d->drivers[new_didx].name);
    return IN_OK;
}

static InputStatus update_vehicle_status(AppData *d) {
    print_vehicles(d, 0);
    if (d->vehicle_count == 0) return IN_OK;

    int vid = 0;
    if (prompt_int("\n請輸入欲更新狀態的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int idx = find_vehicle_index(d, vid);
    if (idx == -1) {
        printf("  [錯誤] 查無此車輛！\n");
        return IN_OK;
    }

    Vehicle *v = &d->vehicles[idx];
    printf("目前狀態：%s\n", vehicle_status_name(v->status));
    int st = 0;
    if (prompt_int("請選擇目標狀態 (0:閒置 4:維修中)：", 0, 4, &st) == IN_EOF) return IN_EOF;

    if (st == VEH_MAINTENANCE) {
        if (v->status != VEH_IDLE || v->current_load_g > 0) {
            printf("  [拒絕] 僅「閒置且空車」的車輛可進廠維修！\n");
            return IN_OK;
        }
        v->status = VEH_MAINTENANCE;
        d->dirty = 1;
        printf("  [成功] 車輛 #%d 已設為「維修中」。\n", vid);
    } else if (st == VEH_IDLE) {
        if (v->status != VEH_MAINTENANCE) {
            printf("  [提示] 僅維修中車輛可手動恢復「閒置」（外出車輛請使用返站卸貨功能）。\n");
            return IN_OK;
        }
        v->status = VEH_IDLE;
        v->cur_x = 0.0;
        v->cur_y = 0.0;
        d->dirty = 1;
        printf("  [成功] 車輛 #%d 已完修恢復「閒置」。\n", vid);
    } else {
        printf("  [錯誤] 無效選項（僅允許於 0:閒置 與 4:維修中 之間手動切換）。\n");
    }
    return IN_OK;
}

static InputStatus query_available_vehicles(const AppData *d) {
    int z = 0;
    if (prompt_int("\n篩選區域 (0:全部 1:北區 2:中區 3:南區)：", 0, 3, &z) == IN_EOF) return IN_EOF;
    double min_w_kg = 0.0;
    if (prompt_double("至少需剩餘載重 (kg，輸入 0 不限制)：", 0.0, MAX_WEIGHT_KG, &min_w_kg) == IN_EOF) {
        return IN_EOF;
    }
    long min_w_g = kg_to_grams(min_w_kg);

    printf("\n==================== 符合條件的可接單車輛 ====================\n");
    print_col("編號", 6);
    print_col("車牌", 10);
    print_col("類型", 10);
    print_col("剩餘載重", 12);
    print_col("區域", 6);
    print_col("配送人員", 14);
    printf("狀態\n");
    printf("----------------------------------------------------------------------------\n");
    size_t cnt = 0;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        int didx = (v->driver_id > 0) ? find_driver_index(d, v->driver_id) : -1;
        long rem_g = v->max_load_g - v->current_load_g;
        if (v->status != VEH_IDLE && v->status != VEH_LOADING) continue;
        if (didx == -1 || d->drivers[didx].status != DRV_ASSIGNED) continue;
        if (z != 0 && !is_zone_compatible(v->zone, z)) continue;
        if (rem_g < min_w_g) continue;

        char id_s[16], rem_s[24], drv_s[64];
        snprintf(id_s, sizeof(id_s), "%d", v->id);
        snprintf(rem_s, sizeof(rem_s), "%7.3f kg", grams_to_kg(rem_g));
        snprintf(drv_s, sizeof(drv_s), "#%d %s", v->driver_id, d->drivers[didx].name);
        print_col(id_s, 6);
        print_col(v->plate, 10);
        print_col(v->type, 10);
        print_col(rem_s, 12);
        print_col(zone_name(v->zone), 6);
        print_col(drv_s, 14);
        printf("%s\n", vehicle_status_name(v->status));
        cnt++;
    }
    if (cnt == 0) printf("  （查無符合條件的可接單車輛）\n");
    return IN_OK;
}

/* ================= 模組 3：訂單分配與配送管理 ================= */

static InputStatus manual_assign_order(AppData *d) {
    printf("\n--- 待配送訂單 ---\n");
    print_order_header();
    size_t pcnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status == ORD_PENDING) {
            print_order_row(d, &d->orders[i]);
            pcnt++;
        }
    }
    if (pcnt == 0) {
        printf("  （目前沒有待配送訂單）\n");
        return IN_OK;
    }

    print_vehicles(d, 1);

    int oid = 0, vid = 0;
    if (prompt_int("\n請輸入要指派的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    if (prompt_int("請輸入要指派的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;

    int oidx = find_order_index(d, oid);
    int vidx = find_vehicle_index(d, vid);
    if (!validate_assign_order(d, oidx, vidx, 1)) {
        return IN_OK;
    }

    apply_assign_order(d, oidx, vidx);
    const Vehicle *v = &d->vehicles[vidx];
    printf("  [成功] 訂單 #%d 已裝載指派給車輛 #%d (%s / 駕駛:%s)，載重 %.3f/%.3f kg（尚未發車）。\n",
           oid, v->id, v->plate, vehicle_driver_name(d, v->driver_id),
           grams_to_kg(v->current_load_g), grams_to_kg(v->max_load_g));
    return IN_OK;
}

static InputStatus cancel_assignment_menu(AppData *d) {
    printf("\n--- 目前已指派（未發車）之訂單 ---\n");
    print_order_header();
    size_t cnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status == ORD_ASSIGNED) {
            print_order_row(d, &d->orders[i]);
            cnt++;
        }
    }
    if (cnt == 0) {
        printf("  （目前無可取消指派的訂單）\n");
        return IN_OK;
    }

    int oid = 0;
    if (prompt_int("\n請輸入欲取消指派的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    int oidx = find_order_index(d, oid);
    if (oidx == -1) {
        printf("  [錯誤] 查無此訂單！\n");
        return IN_OK;
    }
    int old_vid = d->orders[oidx].vehicle_id;
    if (apply_unassign_order(d, oidx, 1)) {
        printf("  [成功] 已取消訂單 #%d 對車輛 #%d 的指派，訂單退回「待配送」。\n", oid, old_vid);
    }
    return IN_OK;
}

static InputStatus depart_vehicle_menu(AppData *d) {
    printf("\n--- 裝載中待發車車輛 ---\n");
    size_t cnt = 0;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].status == VEH_LOADING) {
            printf("  車輛 #%d (%s | 駕駛:%s) 載重 %.3f/%.3f kg，已裝載 %lu 筆訂單\n",
                   d->vehicles[i].id, d->vehicles[i].plate,
                   vehicle_driver_name(d, d->vehicles[i].driver_id),
                   grams_to_kg(d->vehicles[i].current_load_g),
                   grams_to_kg(d->vehicles[i].max_load_g),
                   (unsigned long)count_vehicle_orders_by_status(d, d->vehicles[i].id, ORD_ASSIGNED));
            cnt++;
        }
    }
    if (cnt == 0) {
        printf("  （目前沒有裝載中待發車的車輛）\n");
        return IN_OK;
    }

    int vid = 0;
    if (prompt_int("\n請輸入要發車出勤的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int vidx = find_vehicle_index(d, vid);
    if (vidx == -1 || d->vehicles[vidx].status != VEH_LOADING) {
        printf("  [拒絕] 車輛不存在或並非「裝載中」狀態。\n");
        return IN_OK;
    }
    int didx = find_driver_index(d, d->vehicles[vidx].driver_id);
    if (didx == -1 || d->drivers[didx].status != DRV_ASSIGNED) {
        printf("  [拒絕] 車輛 #%d 尚未指派有效配送人員，無法發車。\n", vid);
        return IN_OK;
    }

    int new_trip_id = 0;
    if (!next_trip_id(d, &new_trip_id)) {
        printf("  [錯誤] 趟次編號已達上限，無法發車。\n");
        return IN_OK;
    }

    double depart_pct = (double)d->vehicles[vidx].current_load_g /
                        (double)d->vehicles[vidx].max_load_g * 100.0;
    depart_pct = floor(depart_pct * 100.0 + 0.5) / 100.0;
    if (depart_pct < 0.01) depart_pct = 0.01;
    if (depart_pct > 100.0) depart_pct = 100.0;

    size_t moved = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].vehicle_id == vid && d->orders[i].status == ORD_ASSIGNED) {
            d->orders[i].status = ORD_IN_TRANSIT;
            d->orders[i].dispatch_hour = d->current_hour;
            d->orders[i].dispatch_load_pct = depart_pct;
            d->orders[i].trip_id = new_trip_id;
            moved++;
        }
    }
    if (moved == 0) {
        printf("  [拒絕] 此車輛目前沒有已指派訂單，無法發車。\n");
        return IN_OK;
    }

    d->vehicles[vidx].status = VEH_ON_DELIVERY;
    d->vehicles[vidx].current_trip_id = new_trip_id;
    d->dirty = 1;
    char tbuf[32];
    format_hour(d->current_hour, tbuf, sizeof(tbuf));
    printf("  [成功] 車輛 #%d（駕駛：%s）已於 %s 發車出勤（趟次 #%d，發車載重率 %.1f%%），共 %lu 筆訂單進入「配送中」！\n",
           vid, d->drivers[didx].name, tbuf, new_trip_id, depart_pct, (unsigned long)moved);
    return IN_OK;
}

static InputStatus return_vehicle_to_hub_menu(AppData *d) {
    printf("\n--- 返程中待報到卸貨之車輛 ---\n");
    size_t cnt = 0;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        if (d->vehicles[i].status == VEH_RETURNING) {
            printf("  車輛 #%d (%s | 駕駛:%s) 座標(%.2f, %.2f) 車上退貨載重 %.3f kg（%lu 件失敗退回）\n",
                   d->vehicles[i].id, d->vehicles[i].plate,
                   vehicle_driver_name(d, d->vehicles[i].driver_id),
                   d->vehicles[i].cur_x, d->vehicles[i].cur_y,
                   grams_to_kg(d->vehicles[i].current_load_g),
                   (unsigned long)count_vehicle_returned_cargo(d, d->vehicles[i].id));
            cnt++;
        }
    }
    if (cnt == 0) {
        printf("  （目前沒有返程中的車輛）\n");
        return IN_OK;
    }

    int vid = 0;
    if (prompt_int("\n請輸入已返抵物流中心的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int vidx = find_vehicle_index(d, vid);
    if (vidx == -1 || d->vehicles[vidx].status != VEH_RETURNING) {
        printf("  [拒絕] 車輛不存在或並非「返程中」狀態。\n");
        return IN_OK;
    }

    Vehicle *v = &d->vehicles[vidx];
    double back_dist = calc_distance(v->cur_x, v->cur_y, 0.0, 0.0);
    size_t unloaded = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].vehicle_id == vid &&
            d->orders[i].status == ORD_FAILED &&
            d->orders[i].cargo_on_vehicle == 1) {
            d->orders[i].cargo_on_vehicle = 0;
            d->orders[i].vehicle_id = 0;
            unloaded++;
        }
    }

    v->current_load_g = 0;
    v->cur_x = 0.0;
    v->cur_y = 0.0;
    v->status = VEH_IDLE;
    v->current_trip_id = 0;
    d->dirty = 1;

    printf("  [成功] 車輛 #%d 已返抵物流中心 (0.00, 0.00)（返程直線距離 %.2f km），\n",
           vid, back_dist);
    printf("         已卸除退回倉庫貨物 %lu 件，狀態恢復為「閒置」。\n", (unsigned long)unloaded);
    return IN_OK;
}

static InputStatus generate_delivery_manifest(const AppData *d) {
    print_vehicles(d, 0);
    int vid = 0;
    if (prompt_int("\n請輸入欲產生配送清單的車輛編號（0 顯示全部載貨中車輛）：", 0, INT_MAX, &vid) == IN_EOF) {
        return IN_EOF;
    }

    size_t printed = 0;
    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        if (vid != 0 && v->id != vid) continue;
        size_t active = count_vehicle_orders_by_status(d, v->id, ORD_ASSIGNED) +
                        count_vehicle_orders_by_status(d, v->id, ORD_IN_TRANSIT) +
                        count_vehicle_returned_cargo(d, v->id);
        if (vid == 0 && active == 0) continue;

        printed++;
        printf("\n================ 車輛 #%d 載貨與配送清單 ================\n", v->id);
        printf("車牌：%s | 車型：%s | 駕駛：%s | 區域：%s\n",
               v->plate, v->type, vehicle_driver_name(d, v->driver_id), zone_name(v->zone));
        printf("載重：%.3f / %.3f kg (%.1f%%) | 狀態：%s | 座標：(%.2f, %.2f)\n",
               grams_to_kg(v->current_load_g), grams_to_kg(v->max_load_g),
               (v->max_load_g > 0 ? (double)v->current_load_g / (double)v->max_load_g * 100.0 : 0.0),
               vehicle_status_name(v->status), v->cur_x, v->cur_y);
        printf("---------------------------------------------------------\n");
        if (active == 0) {
            printf("  （此車輛目前車上無任何貨物）\n");
            continue;
        }
        print_order_header();
        for (size_t j = 0; j < d->order_count; j++) {
            const Order *o = &d->orders[j];
            if (o->vehicle_id == v->id && o->cargo_on_vehicle == 1) {
                print_order_row(d, o);
            }
        }
    }
    if (printed == 0) printf("  （查無對應車輛或目前無任何載貨車輛）\n");
    return IN_OK;
}

static InputStatus complete_delivery_menu(AppData *d) {
    printf("\n--- 目前配送中（已發車）之訂單 ---\n");
    print_order_header();
    size_t cnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status == ORD_IN_TRANSIT) {
            print_order_row(d, &d->orders[i]);
            cnt++;
        }
    }
    if (cnt == 0) {
        printf("  （目前無配送中訂單；若訂單為「已指派」，請先執行車輛發車）\n");
        return IN_OK;
    }

    int oid = 0;
    if (prompt_int("\n請輸入欲回報結果的訂單編號：", 1, INT_MAX, &oid) == IN_EOF) return IN_EOF;
    int oidx = find_order_index(d, oid);
    if (oidx == -1) {
        printf("  [錯誤] 查無此訂單！\n");
        return IN_OK;
    }

    int res = 0;
    if (prompt_int("請輸入配送結果 (1:已送達 0:配送失敗)：", 0, 1, &res) == IN_EOF) return IN_EOF;
    return record_delivery_result(d, oidx, res);
}

static void view_delivery_records(const AppData *d) {
    printf("\n==================== 歷史配送紀錄（共 %lu 筆）====================\n",
           (unsigned long)d->record_count);
    if (d->record_count == 0) {
        printf("  （目前無配送紀錄）\n");
        return;
    }
    print_col("紀錄ID", 6);
    print_col("趟次", 6);
    print_col("單號", 6);
    print_col("車輛", 6);
    print_col("駕駛員", 10);
    print_col("距離km", 7);
    print_col("作業hr", 6);
    print_col("跨時", 5);
    print_col("發車載重", 8);
    print_col("結果", 6);
    print_col("準時", 6);
    print_col("貨物處置", 12);
    print_col("結案時間", 10);
    printf("備註\n");
    printf("-----------------------------------------------------------------------------------------------------------------------\n");
    for (size_t i = 0; i < d->record_count; i++) {
        const DeliveryRecord *r = &d->records[i];
        char rid_s[16], tid_s[16], oid_s[16], vid_s[16], dist_s[16], act_s[16], elp_s[16], pct_s[16], tbuf[32];
        snprintf(rid_s, sizeof(rid_s), "%d", r->record_id);
        snprintf(tid_s, sizeof(tid_s), "%d", r->trip_id);
        snprintf(oid_s, sizeof(oid_s), "%d", r->order_id);
        snprintf(vid_s, sizeof(vid_s), "%d", r->vehicle_id);
        snprintf(dist_s, sizeof(dist_s), "%6.2f", r->distance);
        snprintf(act_s, sizeof(act_s), "%5.2f", r->actual_hours);
        snprintf(elp_s, sizeof(elp_s), "%4d", r->elapsed_hours);
        snprintf(pct_s, sizeof(pct_s), "%6.1f%%", r->dispatch_load_pct);
        format_hour(r->completed_hour, tbuf, sizeof(tbuf));
        const char *ot_str = (r->is_success == 0) ? "不適用" : (r->is_ontime ? "準時" : "延遲");

        print_col(rid_s, 6);
        print_col(tid_s, 6);
        print_col(oid_s, 6);
        print_col(vid_s, 6);
        print_col(r->driver_name, 10);
        print_col(dist_s, 7);
        print_col(act_s, 6);
        print_col(elp_s, 5);
        print_col(pct_s, 8);
        print_col(r->is_success ? "成功" : "失敗", 6);
        print_col(ot_str, 6);
        print_col(disposition_name(r->cargo_disposition), 12);
        print_col(tbuf, 10);
        printf("%s\n", r->note);
    }
}

/* ================= 模組 4：智慧訂單分配與配送路徑規劃 ================= */

static void smart_auto_assign(AppData *d) {
    size_t pcnt = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status == ORD_PENDING) pcnt++;
    }
    if (pcnt == 0) {
        printf("\n[智慧排程] 目前沒有待配送訂單需要分配。\n");
        return;
    }
    if (d->vehicle_count == 0) {
        printf("\n[智慧排程] 目前沒有任何車輛。\n");
        return;
    }

    int *pending_idx = (int *)malloc(pcnt * sizeof(int));
    double *plan_x = (double *)malloc(d->vehicle_count * sizeof(double));
    double *plan_y = (double *)malloc(d->vehicle_count * sizeof(double));
    if (pending_idx == NULL || plan_x == NULL || plan_y == NULL) {
        free(pending_idx);
        free(plan_x);
        free(plan_y);
        printf("  [錯誤] 記憶體不足，無法執行智慧排程。\n");
        return;
    }

    size_t idx = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status == ORD_PENDING) {
            pending_idx[idx++] = (int)i;
        }
    }

    for (size_t v = 0; v < d->vehicle_count; v++) {
        plan_x[v] = d->vehicles[v].cur_x;
        plan_y[v] = d->vehicles[v].cur_y;
    }

    /* 優先級排程排序：優先級高 -> 截止時間早 -> 較重優先 */
    for (size_t i = 0; i + 1 < pcnt; i++) {
        for (size_t j = 0; j + 1 + i < pcnt; j++) {
            const Order *a = &d->orders[pending_idx[j]];
            const Order *b = &d->orders[pending_idx[j + 1]];
            int swap = 0;
            if (a->priority > b->priority) swap = 1;
            else if (a->priority == b->priority && a->deadline_hour > b->deadline_hour) swap = 1;
            else if (a->priority == b->priority && a->deadline_hour == b->deadline_hour && a->weight_g < b->weight_g) swap = 1;
            if (swap) {
                int tmp = pending_idx[j];
                pending_idx[j] = pending_idx[j + 1];
                pending_idx[j + 1] = tmp;
            }
        }
    }

    printf("\n================ 智慧訂單自動分配結果 ================\n");
    printf("策略：優先級排程 (Priority) + 模擬距離與負載均衡評分\n");
    printf("說明：分配後訂單進入「已指派（裝載中）」，實際發車請至選單 3 執行。\n\n");

    size_t assigned_cnt = 0, failed_cnt = 0;
    for (size_t i = 0; i < pcnt; i++) {
        int oidx = pending_idx[i];
        const Order *o = &d->orders[oidx];
        int cidx = find_customer_index(d, o->customer_id);
        if (cidx == -1) {
            failed_cnt++;
            printf("  [略過異常] 訂單 #%d 參照不存在的客戶 #%d，無法指派。\n", o->id, o->customer_id);
            continue;
        }

        const Customer *c = &d->customers[cidx];
        int best_v = -1;
        double best_score = 1e300;

        for (size_t v = 0; v < d->vehicle_count; v++) {
            if (!validate_assign_order(d, oidx, (int)v, 0)) continue;

            double dist = calc_distance(plan_x[v], plan_y[v], c->x, c->y);
            double new_ratio = (double)(d->vehicles[v].current_load_g + o->weight_g) /
                               (double)d->vehicles[v].max_load_g;
            double zone_penalty = (d->vehicles[v].zone == c->zone) ? 0.0 : 5.0;
            double score = dist + new_ratio * 20.0 + zone_penalty;

            if (is_finite_double(score) && score < best_score) {
                best_score = score;
                best_v = (int)v;
            }
        }

        if (best_v != -1) {
            apply_assign_order(d, oidx, best_v);
            plan_x[best_v] = c->x;
            plan_y[best_v] = c->y;
            assigned_cnt++;
            printf("  [已指派] 訂單 #%d (%s / %.3fkg / %s) -> 車輛 #%d (%s, 載重 %.3f/%.3fkg)\n",
                   o->id, priority_name(o->priority), grams_to_kg(o->weight_g),
                   zone_name(c->zone), d->vehicles[best_v].id,
                   vehicle_driver_name(d, d->vehicles[best_v].driver_id),
                   grams_to_kg(d->vehicles[best_v].current_load_g),
                   grams_to_kg(d->vehicles[best_v].max_load_g));
        } else {
            failed_cnt++;
            printf("  [未指派] 訂單 #%d (%s / %.3fkg / %s) -> 無符合條件或剩餘載重不足之可用車輛\n",
                   o->id, priority_name(o->priority), grams_to_kg(o->weight_g), zone_name(c->zone));
        }
    }

    printf("------------------------------------------------------\n");
    printf("自動分配完成：成功 %lu 筆，待人工處理 %lu 筆。\n",
           (unsigned long)assigned_cnt, (unsigned long)failed_cnt);

    free(pending_idx);
    free(plan_x);
    free(plan_y);
}

static InputStatus plan_vehicle_route(const AppData *d) {
    print_vehicles(d, 0);
    int vid = 0;
    if (prompt_int("\n請輸入欲規劃路徑的車輛編號：", 1, INT_MAX, &vid) == IN_EOF) return IN_EOF;
    int vidx = find_vehicle_index(d, vid);
    if (vidx == -1) {
        printf("  [錯誤] 查無此車輛！\n");
        return IN_OK;
    }

    const Vehicle *v = &d->vehicles[vidx];
    int target_status = -1;
    if (v->status == VEH_LOADING) {
        target_status = ORD_ASSIGNED;
    } else if (v->status == VEH_ON_DELIVERY) {
        target_status = ORD_IN_TRANSIT;
    } else {
        printf("  [提示] 車輛 #%d 目前狀態為「%s」，沒有待規劃之配送站點。\n",
               vid, vehicle_status_name(v->status));
        return IN_OK;
    }

    size_t scnt = count_vehicle_orders_by_status(d, vid, target_status);
    if (scnt == 0) {
        printf("  [提示] 車輛 #%d 目前沒有符合條件的配送訂單。\n", vid);
        return IN_OK;
    }

    int *stop_idx = (int *)malloc(scnt * sizeof(int));
    int *visited = (int *)calloc(scnt, sizeof(int));
    if (stop_idx == NULL || visited == NULL) {
        free(stop_idx);
        free(visited);
        printf("  [錯誤] 記憶體不足，無法規劃路徑。\n");
        return IN_OK;
    }

    size_t pos = 0;
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].vehicle_id == vid && d->orders[i].status == target_status) {
            stop_idx[pos++] = (int)i;
        }
    }

    printf("\n請選擇路徑規劃策略（均以平面座標直線距離模擬，為啟發式建議順序，不保證全域最短）：\n");
    printf("1. 最近鄰演算法（Nearest Neighbor — 每步選最近未訪站點）\n");
    printf("2. 優先級 + 最近鄰混合排程（優先送高優先級，同級選最近站點）\n");
    int mode = 0;
    if (prompt_int("請選擇 (1/2)：", 1, 2, &mode) == IN_EOF) {
        free(stop_idx);
        free(visited);
        return IN_EOF;
    }

    double cur_x = (v->status == VEH_LOADING) ? 0.0 : v->cur_x;
    double cur_y = (v->status == VEH_LOADING) ? 0.0 : v->cur_y;
    double total_dist = 0.0;
    double avg_speed = 30.0;

    printf("\n================ 車輛 #%d (%s) %s建議配送順序 ================\n",
           v->id, vehicle_driver_name(d, v->driver_id),
           (mode == 2) ? "優先級+最近鄰" : "最近鄰");
    printf("模式：%s | 距離計算：平面座標模擬直線距離\n",
           (v->status == VEH_LOADING) ? "出車前規劃（起點：物流中心 0.00, 0.00）"
                                      : "途中重規劃（起點：車輛目前實際位置）");
    printf("起始座標：(%.2f, %.2f)\n", cur_x, cur_y);

    size_t planned_steps = 0;
    for (size_t step = 1; step <= scnt; step++) {
        int best_k = -1;
        int best_prio = 99;
        double best_dist = 1e300;

        for (size_t k = 0; k < scnt; k++) {
            if (visited[k]) continue;
            const Order *o = &d->orders[stop_idx[k]];
            int cidx = find_customer_index(d, o->customer_id);
            if (cidx == -1) continue;

            double dist = calc_distance(cur_x, cur_y, d->customers[cidx].x, d->customers[cidx].y);
            if (!is_finite_double(dist)) continue;

            if (mode == 2) {
                if (o->priority < best_prio || (o->priority == best_prio && dist < best_dist)) {
                    best_prio = o->priority;
                    best_dist = dist;
                    best_k = (int)k;
                }
            } else {
                if (dist < best_dist) {
                    best_dist = dist;
                    best_k = (int)k;
                }
            }
        }

        if (best_k < 0) {
            printf("  [警告] 剩餘站點存在無效客戶座標，已中止後續規劃。\n");
            break;
        }

        visited[best_k] = 1;
        planned_steps++;
        const Order *o = &d->orders[stop_idx[best_k]];
        const Customer *c = &d->customers[find_customer_index(d, o->customer_id)];

        total_dist += best_dist;
        cur_x = c->x;
        cur_y = c->y;

        double eta_hours = total_dist / avg_speed + (double)planned_steps * 0.25;
        char ddl[32];
        format_hour(o->deadline_hour, ddl, sizeof(ddl));

        printf("  第 %lu 站 -> 訂單 #%d [%s] | %s (%s) | 本段 %.2f km | 累計 %.2f km | 模擬預估 +%.1fhr (期限 %s)\n",
               (unsigned long)planned_steps, o->id, priority_name(o->priority),
               c->name, c->address, best_dist, total_dist, eta_hours, ddl);
    }

    double back_dist = calc_distance(cur_x, cur_y, 0.0, 0.0);
    printf("預計返回物流中心 (0.00, 0.00)：%.2f km\n", back_dist);
    printf("------------------------------------------------------------------\n");
    printf("規劃站數：%lu 站 | 模擬配送段距離：%.2f km | 含返程模擬總里程：%.2f km\n",
           (unsigned long)planned_steps, total_dist, total_dist + back_dist);

    free(stop_idx);
    free(visited);
    return IN_OK;
}

/* ================= 模組 5：配送效率分析與異常偵測 ================= */

static void show_analytics_and_anomalies(const AppData *d) {
    char now_str[32];
    format_hour(d->current_hour, now_str, sizeof(now_str));
    printf("\n==================== 配送效率分析報表（系統時間：%s）====================\n", now_str);

    /* 1. 訂單狀態總覽 */
    size_t cnt_stat[6] = {0};
    for (size_t i = 0; i < d->order_count; i++) {
        if (d->orders[i].status >= 0 && d->orders[i].status <= 5) {
            cnt_stat[d->orders[i].status]++;
        }
    }
    printf("[一、訂單狀態總覽] 總計 %lu 筆\n", (unsigned long)d->order_count);
    printf("  待配送:%lu | 已指派:%lu | 配送中:%lu | 已送達:%lu | 配送失敗:%lu | 已取消:%lu\n\n",
           (unsigned long)cnt_stat[0], (unsigned long)cnt_stat[1], (unsigned long)cnt_stat[2],
           (unsigned long)cnt_stat[3], (unsigned long)cnt_stat[4], (unsigned long)cnt_stat[5]);

    /* 2. 歷史配送紀錄指標（拆分成功件與全部嘗試，分母透明） */
    size_t succ = 0, fail = 0, ontime = 0, delayed = 0;
    double sum_all_act = 0.0, sum_all_elp = 0.0, sum_all_dist = 0.0;
    double sum_suc_act = 0.0, sum_suc_elp = 0.0, sum_suc_dist = 0.0;
    for (size_t i = 0; i < d->record_count; i++) {
        const DeliveryRecord *r = &d->records[i];
        sum_all_act += r->actual_hours;
        sum_all_elp += (double)r->elapsed_hours;
        sum_all_dist += r->distance;
        if (r->is_success) {
            succ++;
            sum_suc_act += r->actual_hours;
            sum_suc_elp += (double)r->elapsed_hours;
            sum_suc_dist += r->distance;
            if (r->is_ontime == 1) ontime++;
            else delayed++;
        } else {
            fail++;
        }
    }

    printf("[二、配送效率核心指標]（依據實際結案紀錄，共 %lu 筆）\n", (unsigned long)d->record_count);
    if (d->record_count > 0) {
        printf("  配送成功率（成功件 / 總紀錄）        ：%.1f%% (%lu / %lu)\n",
               (double)succ / (double)d->record_count * 100.0,
               (unsigned long)succ, (unsigned long)d->record_count);
        printf("  準時送達率（準時件 / 成功送達件）    ：%.1f%% (%lu / %lu)\n",
               (succ > 0 ? (double)ontime / (double)succ * 100.0 : 0.0),
               (unsigned long)ontime, (unsigned long)succ);
        if (succ > 0) {
            printf("  成功送達平均耗時（作業 / 系統跨時）  ：%.2f hr / %.2f hr（分母 %lu 件）\n",
                   sum_suc_act / (double)succ, sum_suc_elp / (double)succ, (unsigned long)succ);
            printf("  成功送達平均距離                     ：%.2f km（分母 %lu 件）\n",
                   sum_suc_dist / (double)succ, (unsigned long)succ);
        }
        printf("  全部嘗試平均耗時（作業 / 系統跨時）  ：%.2f hr / %.2f hr（分母 %lu 件）\n",
               sum_all_act / (double)d->record_count,
               sum_all_elp / (double)d->record_count,
               (unsigned long)d->record_count);
        printf("  全部嘗試平均距離                     ：%.2f km（分母 %lu 件）\n",
               sum_all_dist / (double)d->record_count, (unsigned long)d->record_count);
        printf("  配送異常總次數                       ：%lu 次（配送失敗 %lu 次 + 成功但延遲 %lu 次）\n\n",
               (unsigned long)(fail + delayed), (unsigned long)fail, (unsigned long)delayed);
    } else {
        printf("  （尚無歷史配送紀錄）\n\n");
    }

    /* 3. 車隊當下與歷史累積利用率（以趟次 trip_id 去重計算工時與平均發車載重） */
    size_t usable = 0, active_veh = 0, fleet_trips = 0;
    double sum_now_util = 0.0, fleet_trip_pct_sum = 0.0;

    printf("[三、車隊載重與歷史作業利用率]（工時與發車載重按趟次去重，避免同趟多單重複計算）\n");
    print_col("車輛", 6);
    print_col("車牌", 10);
    print_col("駕駛", 10);
    print_col("區域", 6);
    print_col("狀態", 8);
    print_col("當下載重率", 10);
    print_col("趟數", 5);
    print_col("件數(成/總)", 11);
    print_col("累積里程", 10);
    print_col("累積工時", 9);
    printf("歷史平均發車載重\n");
    printf("------------------------------------------------------------------------------------------------------------------\n");

    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        double now_u = (v->max_load_g > 0) ? ((double)v->current_load_g / (double)v->max_load_g * 100.0) : 0.0;

        size_t v_tot = 0, v_suc = 0, v_trips = 0;
        double v_dist = 0.0, v_hrs = 0.0, v_pct_sum = 0.0;
        for (size_t r = 0; r < d->record_count; r++) {
            if (d->records[r].vehicle_id != v->id) continue;
            v_tot++;
            if (d->records[r].is_success) v_suc++;
            v_dist += d->records[r].distance;

            int tid = d->records[r].trip_id;
            int seen = 0;
            for (size_t prev = 0; prev < r; prev++) {
                if (d->records[prev].vehicle_id == v->id && d->records[prev].trip_id == tid) {
                    seen = 1;
                    break;
                }
            }
            if (!seen) {
                double trip_max_h = d->records[r].actual_hours;
                for (size_t nxt = r + 1; nxt < d->record_count; nxt++) {
                    if (d->records[nxt].vehicle_id == v->id && d->records[nxt].trip_id == tid) {
                        if (d->records[nxt].actual_hours > trip_max_h) {
                            trip_max_h = d->records[nxt].actual_hours;
                        }
                    }
                }
                v_trips++;
                v_hrs += trip_max_h;
                v_pct_sum += d->records[r].dispatch_load_pct;
            }
        }

        fleet_trips += v_trips;
        fleet_trip_pct_sum += v_pct_sum;

        char id_s[16], now_s[16], trip_s[16], cnt_s[24], dist_s[16], hr_s[16], hist_s[16];
        snprintf(id_s, sizeof(id_s), "#%d", v->id);
        snprintf(now_s, sizeof(now_s), "%6.1f%%", now_u);
        snprintf(trip_s, sizeof(trip_s), "%4lu", (unsigned long)v_trips);
        snprintf(cnt_s, sizeof(cnt_s), "%lu / %lu", (unsigned long)v_suc, (unsigned long)v_tot);
        snprintf(dist_s, sizeof(dist_s), "%6.1f km", v_dist);
        snprintf(hr_s, sizeof(hr_s), "%5.1f hr", v_hrs);
        if (v_trips > 0) snprintf(hist_s, sizeof(hist_s), "%6.1f%%", v_pct_sum / (double)v_trips);
        else safe_strcpy(hist_s, sizeof(hist_s), "   -");

        print_col(id_s, 6);
        print_col(v->plate, 10);
        print_col(vehicle_driver_name(d, v->driver_id), 10);
        print_col(zone_name(v->zone), 6);
        print_col(vehicle_status_name(v->status), 8);
        print_col(now_s, 10);
        print_col(trip_s, 5);
        print_col(cnt_s, 11);
        print_col(dist_s, 10);
        print_col(hr_s, 9);
        printf("%s\n", hist_s);

        if (v->status != VEH_MAINTENANCE) {
            usable++;
            sum_now_util += now_u;
            if (v->status != VEH_IDLE) active_veh++;
        }
    }
    if (usable > 0) {
        printf("  -> 當下車隊出勤率（任務中 / 非維修車）：%.1f%% (%lu / %lu) | 當下平均載重率：%.1f%%\n",
               (double)active_veh / (double)usable * 100.0,
               (unsigned long)active_veh, (unsigned long)usable,
               sum_now_util / (double)usable);
    }
    if (fleet_trips > 0) {
        printf("  -> 歷史全車隊平均發車載重率（按趟次平均，共 %lu 趟）：%.1f%%\n\n",
               (unsigned long)fleet_trips, fleet_trip_pct_sum / (double)fleet_trips);
    } else {
        printf("\n");
    }

    /* 4. 自動異常偵測告警 */
    printf("==================== 自動異常偵測告警 ====================\n");
    size_t alert_count = 0;

    for (size_t i = 0; i < d->order_count; i++) {
        const Order *o = &d->orders[i];
        if (o->status == ORD_PENDING || o->status == ORD_ASSIGNED || o->status == ORD_IN_TRANSIT) {
            int rem = o->deadline_hour - d->current_hour;
            if (rem < 0) {
                printf("  [嚴重逾期] 訂單 #%d (%s) 已超過期限 %d 小時！\n",
                       o->id, order_status_name(o->status), -rem);
                alert_count++;
            } else if (rem <= 2) {
                printf("  [即將逾期] 訂單 #%d (%s) 距離期限僅剩 %d 小時，請優先處理！\n",
                       o->id, order_status_name(o->status), rem);
                alert_count++;
            }

            int elapsed = d->current_hour - o->created_hour;
            if (elapsed >= 6) {
                printf("  [滯留警告] 訂單 #%d (%s) 建立至今已 %d 小時尚未完成！\n",
                       o->id, order_status_name(o->status), elapsed);
                alert_count++;
            }
        } else if (o->status == ORD_FAILED) {
            if (o->cargo_on_vehicle == 1) {
                printf("  [失敗留車] 訂單 #%d 配送失敗且貨物仍在車輛 #%d 上，待返站卸貨！\n",
                       o->id, o->vehicle_id);
            } else {
                printf("  [失敗未重派] 訂單 #%d 配送失敗後尚未重新安排或結案取消（%s）！\n",
                       o->id, (o->deadline_hour < d->current_hour) ? "已逾原期限" : "待處理");
            }
            alert_count++;
        }
    }

    for (size_t i = 0; i < d->vehicle_count; i++) {
        const Vehicle *v = &d->vehicles[i];
        if (v->status != VEH_MAINTENANCE && v->max_load_g > 0) {
            double u = (double)v->current_load_g / (double)v->max_load_g * 100.0;
            if (u >= 85.0) {
                printf("  [高載重風險] 車輛 #%d (%s) 載重率高達 %.1f%%，接近上限！\n",
                       v->id, vehicle_driver_name(d, v->driver_id), u);
                alert_count++;
            }
        }
        if (v->status == VEH_RETURNING) {
            size_t ret_cnt = count_vehicle_returned_cargo(d, v->id);
            printf("  [待返站報到] 車輛 #%d (%s) 處於返程中（車上退貨 %lu 件），請安排返站卸貨。\n",
                   v->id, vehicle_driver_name(d, v->driver_id), (unsigned long)ret_cnt);
            alert_count++;
        }
    }

    /* 各區域內出勤車輛負載不均偵測（避免跨區或與閒置空車比較造成誤報） */
    for (int z = ZONE_NORTH; z <= ZONE_ALL; z++) {
        size_t z_loaded = 0;
        double umax = -1.0, umin = 999.0;
        int imax = -1, imin = -1;
        for (size_t i = 0; i < d->vehicle_count; i++) {
            const Vehicle *v = &d->vehicles[i];
            if (v->zone != z) continue;
            if (v->status != VEH_LOADING && v->status != VEH_ON_DELIVERY) continue;
            double u = (double)v->current_load_g / (double)v->max_load_g * 100.0;
            z_loaded++;
            if (u > umax) { umax = u; imax = v->id; }
            if (u < umin) { umin = u; imin = v->id; }
        }
        if (z_loaded >= 2 && (umax - umin) >= 40.0) {
            printf("  [負載不均] %s內出勤車輛載重落差達 %.1f%%（最高：車輛 #%d %.1f%%；最低：車輛 #%d %.1f%%），建議重新調度！\n",
                   zone_name(z), umax - umin, imax, umax, imin, umin);
            alert_count++;
        }
    }

    if (alert_count == 0) {
        printf("  （目前系統運作正常，無任何異常告警）\n");
    }
}

/* ================= 預設展示資料（完全一致且不覆蓋正式檔） ================= */

static InputStatus load_demo_data_safe(AppData *app, char *active_file, size_t active_size) {
    printf("\n[警告] 載入展示資料將替換目前記憶體中的工作內容%s，\n",
           app->dirty ? "（注意：目前有未存檔變更將被捨棄）" : "");
    printf("       並將存檔路徑切換為獨立檔案「%s」（不會覆蓋正式檔 %s）。\n",
           FILE_DEMO, FILE_FORMAL);

    char confirm[16];
    InputStatus st = prompt_string("請輸入 YES 確認載入展示資料，或按 Enter 取消：", confirm, sizeof(confirm), 1);
    if (st == IN_EOF) return IN_EOF;
    if (st != IN_OK || strcmp(confirm, "YES") != 0) {
        printf("  [提示] 已取消載入展示資料。\n");
        return IN_OK;
    }

    /* 已有展示檔時讓使用者選擇，避免上次的操作結果被初始資料蓋掉 */
    if (file_exists(FILE_DEMO)) {
        int mode = 0;
        if (prompt_int("偵測到先前的展示檔。(1:載入上次存檔 2:重設為初始展示資料)：", 1, 2, &mode) == IN_EOF) {
            return IN_EOF;
        }
        if (mode == 1) {
            if (load_app_data(app, FILE_DEMO)) {
                safe_strcpy(active_file, active_size, FILE_DEMO);
                printf("  [系統] 已載入上次的展示檔 %s。\n", FILE_DEMO);
            } else {
                printf("  [提示] 展示檔無法載入；如要重建，請再選 8 並選 2。\n");
            }
            return IN_OK;
        }
    }

    AppData temp;
    app_data_init(&temp);
    temp.current_hour = 12; /* D1 12:00 */

    Driver d_init[5] = {
        {5001, "李大仁", "0911-111111", DRV_ASSIGNED},
        {5002, "周杰倫", "0922-222222", DRV_ASSIGNED},
        {5003, "蔡依林", "0933-333333", DRV_ASSIGNED},
        {5004, "林書豪", "0944-444444", DRV_ASSIGNED},
        {5005, "陳柏霖", "0955-555555", DRV_AVAILABLE}
    };

    Customer c_init[5] = {
        {1001, "王小明", "0912-345678", ZONE_NORTH,   "台北市內湖區瑞光路100號",  6.5,  8.0},
        {1002, "林美玲", "0922-111222", ZONE_NORTH,   "台北市士林區中正路50號",   2.0,  9.5},
        {1003, "陳大華", "0933-456789", ZONE_CENTRAL, "台北市大安區忠孝東路三段", 1.5,  2.0},
        {1004, "張志強", "0955-888999", ZONE_CENTRAL, "台北市信義區松仁路88號",   4.5,  1.0},
        {1005, "黃雅婷", "0966-777888", ZONE_SOUTH,   "新北市新店區北新路200號",  2.5, -7.5}
    };

    Vehicle v_init[4] = {
        {2001, "KAA-1001", "小貨車",   100000L,      0L, ZONE_NORTH,   5001, VEH_IDLE,        0.0, 0.0,    0},
        {2002, "KBB-2002", "冷鏈貨車", 150000L, 135000L, ZONE_CENTRAL, 5002, VEH_ON_DELIVERY, 0.0, 0.0, 6004},
        {2003, "KCC-3003", "全區貨車", 200000L,      0L, ZONE_ALL,     5003, VEH_IDLE,        0.0, 0.0,    0},
        {2004, "KDD-4004", "大貨車",   500000L,      0L, ZONE_SOUTH,   5004, VEH_MAINTENANCE, 0.0, 0.0,    0}
    };

    /* 3001~3003 為完整保留之歷史已結案訂單，供 4001~4003 紀錄合法關聯；3004/3005 為車輛 2002 同趟次 (6004) 配送中 */
    Order o_init[9] = {
        {3001, 1001, "日用百貨", 15000L, PRIO_NORMAL, 6, 12, ORD_DELIVERED,  2001,  8,  8, 0, 15.00, 6001},
        {3002, 1003, "生鮮食品", 10000L, PRIO_HIGH,   6,  9, ORD_DELIVERED,  2002,  8,  8, 0,  6.67, 6002},
        {3003, 1005, "文具用品", 25000L, PRIO_NORMAL, 6, 12, ORD_FAILED,     0,     8,  9, 0, 12.50, 6003},
        {3004, 1003, "一般包裹", 90000L, PRIO_NORMAL, 8, 18, ORD_IN_TRANSIT, 2002, 11, 11, 1, 90.00, 6004},
        {3005, 1004, "醫療器材", 45000L, PRIO_URGENT,10, 14, ORD_IN_TRANSIT, 2002, 11, 11, 1, 90.00, 6004},
        {3006, 1001, "冷鏈生鮮", 35000L, PRIO_URGENT, 6, 13, ORD_PENDING,    0,     0,  0, 0,  0.00,    0},
        {3007, 1002, "電子零件", 20000L, PRIO_HIGH,   9, 16, ORD_PENDING,    0,     0,  0, 0,  0.00,    0},
        {3008, 1005, "大型家電", 60000L, PRIO_HIGH,   5, 11, ORD_PENDING,    0,     0,  0, 0,  0.00,    0},
        {3009, 1003, "書籍文件", 12000L, PRIO_NORMAL,11, 20, ORD_PENDING,    0,     0,  0, 0,  0.00,    0}
    };

    DeliveryRecord r_init[3] = {
        {4001, 3001, 2001, 5001, "李大仁",  9.20, 1.20, 2, 15.00, 1,  1, CARGO_DISP_DELIVERED,  10, 6001, "本人簽收"},
        {4002, 3002, 2002, 5002, "周杰倫",  5.40, 1.80, 2,  6.67, 1,  0, CARGO_DISP_DELIVERED,  10, 6002, "交通壅塞延遲"},
        {4003, 3003, 2003, 5003, "蔡依林", 11.80, 1.80, 2, 12.50, 0, -1, CARGO_DISP_ON_VEHICLE, 11, 6003, "收件人不在已退倉"}
    };

    if (!ensure_driver_cap(&temp, 5) || !ensure_customer_cap(&temp, 5) ||
        !ensure_vehicle_cap(&temp, 4) || !ensure_order_cap(&temp, 9) ||
        !ensure_record_cap(&temp, 3)) {
        printf("  [錯誤] 記憶體不足，無法建立展示資料。\n");
        app_data_free(&temp);
        return IN_OK;
    }

    for (size_t i = 0; i < 5; i++) temp.drivers[temp.driver_count++] = d_init[i];
    for (size_t i = 0; i < 5; i++) temp.customers[temp.customer_count++] = c_init[i];
    for (size_t i = 0; i < 4; i++) temp.vehicles[temp.vehicle_count++] = v_init[i];
    for (size_t i = 0; i < 9; i++) temp.orders[temp.order_count++] = o_init[i];
    for (size_t i = 0; i < 3; i++) temp.records[temp.record_count++] = r_init[i];

    if (validate_app_data(&temp, 1) != 0) {
        printf("  [錯誤] 展示資料內部驗證未通過。\n");
        app_data_free(&temp);
        return IN_OK;
    }

    app_data_move(app, &temp);
    safe_strcpy(active_file, active_size, FILE_DEMO);
    if (save_app_data(app, active_file)) {
        app->dirty = 0;
    } else {
        app->dirty = 1;
    }
    printf("  [系統] 已載入完整展示資料並切換至「展示檔：%s」（正式檔未受影響）。\n", active_file);
    return IN_OK;
}

/* ================= 子選單與主程式 ================= */

static InputStatus menu_customer_order(AppData *d) {
    while (1) {
        printf("\n--- [1] 客戶與訂單資料管理 ---\n");
        printf("1. 新增客戶\n");
        printf("2. 查看客戶清單\n");
        printf("3. 新增訂單\n");
        printf("4. 修改訂單（限待配送）\n");
        printf("5. 取消訂單\n");
        printf("6. 查詢訂單\n");
        printf("7. 更新訂單狀態（結案 / 失敗重派）\n");
        printf("0. 返回主選單\n");

        int ch = 0;
        if (prompt_int("請選擇功能 (0~7)：", 0, 7, &ch) == IN_EOF) return IN_EOF;
        InputStatus st = IN_OK;
        switch (ch) {
            case 1: st = add_customer(d); break;
            case 2: list_customers(d); break;
            case 3: st = add_order(d); break;
            case 4: st = modify_order(d); break;
            case 5: st = cancel_order(d); break;
            case 6: st = query_orders(d); break;
            case 7: st = update_order_status_menu(d); break;
            case 0: return IN_OK;
            default: break;
        }
        if (st == IN_EOF) return IN_EOF;
    }
}

static InputStatus menu_vehicle(AppData *d) {
    while (1) {
        printf("\n--- [2] 配送車輛與人員管理 ---\n");
        printf("1. 新增配送人員\n");
        printf("2. 檢視全部配送人員\n");
        printf("3. 修改配送人員資料 / 狀態（可用/休假）\n");
        printf("4. 新增配送車輛\n");
        printf("5. 檢視全部配送車輛\n");
        printf("6. 修改車輛資料\n");
        printf("7. 車輛指派／解除配送人員\n");
        printf("8. 更新車輛狀態（閒置 / 維修）\n");
        printf("9. 查詢可接單車輛\n");
        printf("0. 返回主選單\n");

        int ch = 0;
        if (prompt_int("請選擇功能 (0~9)：", 0, 9, &ch) == IN_EOF) return IN_EOF;
        InputStatus st = IN_OK;
        switch (ch) {
            case 1: st = add_driver(d); break;
            case 2: list_drivers(d, 0); break;
            case 3: st = modify_driver(d); break;
            case 4: st = add_vehicle(d); break;
            case 5: print_vehicles(d, 0); break;
            case 6: st = modify_vehicle(d); break;
            case 7: st = assign_driver_to_vehicle(d); break;
            case 8: st = update_vehicle_status(d); break;
            case 9: st = query_available_vehicles(d); break;
            case 0: return IN_OK;
            default: break;
        }
        if (st == IN_EOF) return IN_EOF;
    }
}

static InputStatus menu_dispatch(AppData *d) {
    while (1) {
        printf("\n--- [3] 訂單分配與配送管理 ---\n");
        printf("1. 手動指派訂單給車輛（裝載檢查：司機/載重/維修/區域）\n");
        printf("2. 取消訂單指派（限未發車）\n");
        printf("3. 車輛發車出勤（裝載中 -> 配送中）\n");
        printf("4. 生成車輛載貨與配送清單\n");
        printf("5. 回報配送結果（已送達 / 配送失敗與退貨處置）\n");
        printf("6. 車輛返站報到與退貨卸載（返程中 -> 閒置）\n");
        printf("7. 查看歷史配送紀錄\n");
        printf("0. 返回主選單\n");

        int ch = 0;
        if (prompt_int("請選擇功能 (0~7)：", 0, 7, &ch) == IN_EOF) return IN_EOF;
        InputStatus st = IN_OK;
        switch (ch) {
            case 1: st = manual_assign_order(d); break;
            case 2: st = cancel_assignment_menu(d); break;
            case 3: st = depart_vehicle_menu(d); break;
            case 4: st = generate_delivery_manifest(d); break;
            case 5: st = complete_delivery_menu(d); break;
            case 6: st = return_vehicle_to_hub_menu(d); break;
            case 7: view_delivery_records(d); break;
            case 0: return IN_OK;
            default: break;
        }
        if (st == IN_EOF) return IN_EOF;
    }
}

static InputStatus menu_smart_routing(AppData *d) {
    while (1) {
        printf("\n--- [4] 智慧訂單分配與配送路徑規劃 ---\n");
        printf("1. 執行智慧自動訂單分配（優先級 + 模擬距離與負載均衡）\n");
        printf("2. 規劃車輛建議配送順序（最近鄰 / 優先級混合排程）\n");
        printf("0. 返回主選單\n");

        int ch = 0;
        if (prompt_int("請選擇功能 (0~2)：", 0, 2, &ch) == IN_EOF) return IN_EOF;
        InputStatus st = IN_OK;
        switch (ch) {
            case 1: smart_auto_assign(d); break;
            case 2: st = plan_vehicle_route(d); break;
            case 0: return IN_OK;
            default: break;
        }
        if (st == IN_EOF) return IN_EOF;
    }
}

static InputStatus advance_system_time(AppData *d) {
    char tbuf[32];
    format_hour(d->current_hour, tbuf, sizeof(tbuf));
    printf("\n目前系統時間：%s\n", tbuf);

    int h = 0;
    if (prompt_int("請輸入要推進的小時數 (1 ~ 720)：", 1, MAX_STEP_HOURS, &h) == IN_EOF) {
        return IN_EOF;
    }
    if (d->current_hour > INT_MAX - h) {
        printf("  [錯誤] 時間數值即將溢位，無法推進。\n");
        return IN_OK;
    }
    d->current_hour += h;
    d->dirty = 1;
    format_hour(d->current_hour, tbuf, sizeof(tbuf));
    printf("  [系統] 模擬時間已推進至 %s。\n", tbuf);
    return IN_OK;
}

static InputStatus confirm_discard_if_dirty(const AppData *d, const char *action_name, int *proceed) {
    *proceed = 1;
    if (!d->dirty) return IN_OK;
    printf("  [警告] 目前有尚未存檔的變更，執行「%s」將會捨棄這些修改！\n", action_name);
    int ans = 0;
    if (prompt_int("  確定要捨棄未存檔變更並繼續嗎？(1:確定 0:取消)：", 0, 1, &ans) == IN_EOF) {
        return IN_EOF;
    }
    *proceed = ans;
    return IN_OK;
}

int main(void) {
#ifdef _WIN32
    system("chcp 65001 > nul");
#endif

    AppData app;
    app_data_init(&app);
    char active_file[64];
    safe_strcpy(active_file, sizeof(active_file), FILE_FORMAL);
    char locked_file[64] = ""; /* 載入失敗的檔案：修復重載前禁止覆寫 */

    printf("==========================================================\n");
    printf("                 物流配送與訂單管理系統                     \n");
    printf("==========================================================\n");

    if (file_exists(active_file)) {
        if (load_app_data(&app, active_file)) {
            printf("[系統] 已載入並驗證 %s（司機:%lu, 客戶:%lu, 車輛:%lu, 訂單:%lu, 紀錄:%lu）。\n",
                   active_file,
                   (unsigned long)app.driver_count, (unsigned long)app.customer_count,
                   (unsigned long)app.vehicle_count, (unsigned long)app.order_count,
                   (unsigned long)app.record_count);
        } else {
            safe_strcpy(locked_file, sizeof(locked_file), active_file);
            printf("[警告] %s 載入未通過驗證，已以空白工作區啟動；修復並重新載入前禁止覆寫此檔。\n",
                   active_file);
        }
    } else if (file_exists(FILE_FORMAL ".bak")) {
        if (load_app_data(&app, FILE_FORMAL ".bak")) {
            app.dirty = 1;
            printf("[系統] 找不到正式檔，已自動從備份 %s.bak 復原（請選 6 存檔以重建正式檔）。\n",
                   FILE_FORMAL);
        } else {
            safe_strcpy(locked_file, sizeof(locked_file), FILE_FORMAL);
            printf("[警告] 備份檔 %s.bak 也無法載入，禁止建立新正式檔，請先手動檢查。\n",
                   FILE_FORMAL);
        }
    } else {
        printf("[系統] 尚未偵測到 %s，目前為全新工作區（可選 8 載入獨立展示資料）。\n",
               active_file);
    }

    while (1) {
        char tbuf[32];
        format_hour(app.current_hour, tbuf, sizeof(tbuf));
        printf("\n================ 主選單（時間：%s | 檔案：%s%s）================\n",
               tbuf, active_file, app.dirty ? " *未存檔" : "");
        printf("1. 客戶與訂單資料管理\n");
        printf("2. 配送車輛與人員管理\n");
        printf("3. 訂單分配與配送管理（指派/發車/結案/返站）\n");
        printf("4. 智慧訂單分配與配送路徑規劃\n");
        printf("5. 配送效率分析與異常偵測\n");
        printf("6. 立即存檔（含一致性驗證）\n");
        printf("7. 重新載入目前檔案（失敗不清空現有資料）\n");
        printf("8. 載入展示資料（獨立寫入 %s，不覆蓋正式檔）\n", FILE_DEMO);
        printf("9. 推進系統模擬時間\n");
        printf("10. 執行資料一致性完整性檢查\n");
        printf("11. 切換回正式檔（%s）\n", FILE_FORMAL);
        printf("0. 存檔並離開系統\n");

        int choice = 0;
        if (prompt_int("請輸入功能編號 (0~11)：", 0, 11, &choice) == IN_EOF) {
            printf("\n[系統] 偵測到輸入結束 (EOF)，安全退出（未自動覆寫檔案）。\n");
            break;
        }

        InputStatus st = IN_OK;
        switch (choice) {
            case 1: st = menu_customer_order(&app); break;
            case 2: st = menu_vehicle(&app); break;
            case 3: st = menu_dispatch(&app); break;
            case 4: st = menu_smart_routing(&app); break;
            case 5: show_analytics_and_anomalies(&app); break;
            case 6:
                if (strcmp(active_file, locked_file) == 0) {
                    printf("  [拒絕] %s 先前載入失敗已鎖定保護，請先修復並重新載入（選單 7）後再存檔。\n",
                           active_file);
                } else if (save_app_data(&app, active_file)) {
                    app.dirty = 0;
                }
                break;
            case 7: {
                int go = 1;
                st = confirm_discard_if_dirty(&app, "重新載入檔案", &go);
                if (st == IN_EOF || !go) break;
                if (load_app_data(&app, active_file)) {
                    if (strcmp(active_file, locked_file) == 0) locked_file[0] = '\0';
                    app.dirty = 0;
                    printf("  [系統] 已重新載入 %s 並通過一致性驗證。\n", active_file);
                } else {
                    printf("  [提示] 無法載入 %s，已完整保留原本記憶體中的資料。\n", active_file);
                }
                break;
            }
            case 8:
                st = load_demo_data_safe(&app, active_file, sizeof(active_file));
                break;
            case 9:
                st = advance_system_time(&app);
                break;
            case 10: {
                int errs = validate_app_data(&app, 1);
                if (errs == 0) {
                    printf("  [通過] 全部人員、車輛、客戶、訂單、紀錄關聯與公克級載重總和皆 100%% 一致！\n");
                } else {
                    printf("  [失敗] 共發現 %d 項一致性問題。\n", errs);
                }
                break;
            }
            case 11: {
                if (strcmp(active_file, FILE_FORMAL) == 0) {
                    printf("  [提示] 目前已在正式檔模式（%s）。\n", FILE_FORMAL);
                    break;
                }
                int go = 1;
                st = confirm_discard_if_dirty(&app, "切換回正式檔", &go);
                if (st == IN_EOF || !go) break;

                if (file_exists(FILE_FORMAL)) {
                    if (load_app_data(&app, FILE_FORMAL)) {
                        safe_strcpy(active_file, sizeof(active_file), FILE_FORMAL);
                        if (strcmp(locked_file, FILE_FORMAL) == 0) locked_file[0] = '\0';
                        app.dirty = 0;
                        printf("  [系統] 已切換並載入正式檔 %s。\n", FILE_FORMAL);
                    }
                } else if (file_exists(FILE_FORMAL ".bak")) {
                    if (load_app_data(&app, FILE_FORMAL ".bak")) {
                        safe_strcpy(active_file, sizeof(active_file), FILE_FORMAL);
                        if (strcmp(locked_file, FILE_FORMAL) == 0) locked_file[0] = '\0';
                        app.dirty = 1;
                        printf("  [系統] 正式檔遺失，已從 %s.bak 復原並切換為正式檔模式（請選 6 存檔）。\n",
                               FILE_FORMAL);
                    }
                } else {
                    AppData empty_data;
                    app_data_init(&empty_data);
                    app_data_move(&app, &empty_data);
                    safe_strcpy(active_file, sizeof(active_file), FILE_FORMAL);
                    if (strcmp(locked_file, FILE_FORMAL) == 0) locked_file[0] = '\0';
                    printf("  [系統] 已切換至正式檔 %s（尚無舊檔，已開啟空白工作區）。\n", FILE_FORMAL);
                }
                break;
            }
            case 0:
                if (strcmp(active_file, locked_file) == 0) {
                    printf("  [保護] %s 先前載入失敗已鎖定，禁止覆寫原檔。\n", active_file);
                    int force_exit = 0;
                    if (prompt_int("是否不存檔直接離開？(1:是 0:否)：", 0, 1, &force_exit) == IN_EOF ||
                        force_exit == 1) {
                        app_data_free(&app);
                        return 0;
                    }
                } else if (save_app_data(&app, active_file)) {
                    printf("感謝使用物流配送與訂單管理系統，再見！\n");
                    app_data_free(&app);
                    return 0;
                } else {
                    int force_exit = 0;
                    if (prompt_int("存檔失敗，是否仍要不存檔直接離開？(1:是 0:否)：", 0, 1, &force_exit) == IN_EOF ||
                        force_exit == 1) {
                        app_data_free(&app);
                        return 1;
                    }
                }
                break;
            default:
                break;
        }

        if (st == IN_EOF) {
            printf("\n[系統] 偵測到輸入結束 (EOF)，安全退出（未自動覆寫檔案）。\n");
            break;
        }
    }

    app_data_free(&app);
    return 0;
}
// uwu
//7414