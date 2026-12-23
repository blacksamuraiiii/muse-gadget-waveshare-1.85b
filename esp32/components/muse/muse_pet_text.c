/* SPDX-License-Identifier: Apache-2.0 */
/* Fortune deck v3 (2026-12-23): 30 cards, see muse_pet_text.h. */
#include "muse_pet_text.h"

#include "muse_pet_model.h"
#include <stddef.h>

typedef struct {
    const char *grade;
    const char *gua_name;
    uint8_t yao_mask;   /* bit5 = 上爻 .. bit0 = 初爻, 1 = 阳 */
    uint8_t dong_yao;   /* 0 = 初爻 .. 5 = 上爻 */
    const char *bian_name;
    const char *lines[4];
} muse_pet_fortune_card_t;

/* Grade distribution: 8 大吉 / 12 中吉 / 10 小吉 (index order grouped). */
static const muse_pet_fortune_card_t s_cards[MUSE_PET_FORTUNES] = {
    {"大吉", "地天泰", 0x07, 2u, "地泽临", {"云开雾散见晴空", "好事正在路上来", "莫道前路多风雨", "柳暗花明又一村"}},
    {"大吉", "乾为天", 0x3F, 4u, "火天大有", {"春风得意马蹄疾", "一日看尽长安花", "胸中有丘壑万千", "抬头自有好风光"}},
    {"大吉", "火地晋", 0x28, 1u, "火水未济", {"心有明镜照前路", "所求之事皆可成", "步步登高不回头", "旭日东升照我行"}},
    {"大吉", "火天大有", 0x2F, 3u, "山天大畜", {"阳光正好微风暖", "笑口常开福自来", "仓廪丰实心亦安", "所得皆是好安排"}},
    {"大吉", "风火家人", 0x35, 1u, "风天小畜", {"家人闲坐灯火亲", "平安喜乐是福气", "一桌饭菜香四溢", "笑语盈盈满屋春"}},
    {"大吉", "地风升", 0x06, 0u, "地天泰", {"乘风破浪会有时", "直挂云帆济沧海", "一步一步向上攀", "高处风景更开阔"}},
    {"大吉", "风雷益", 0x31, 2u, "风火家人", {"桃花流水窅然去", "别有天地非人间", "赠人玫瑰手余香", "益人益己福绵长"}},
    {"大吉", "地泽临", 0x03, 1u, "地雷复", {"福星高照喜临门", "万事顺遂笑开颜", "贵人就在身边处", "开口便有好消息"}},
    {"中吉", "地山谦", 0x04, 2u, "坤为地", {"春水初生春林盛", "慢慢来也是快", "谦谦君子温如玉", "不争不抢福自来"}},
    {"中吉", "雷风恒", 0x0E, 1u, "雷山小过", {"稳稳当当过一天", "平安顺遂就是福", "恒心如磐石不动", "日积月累见真章"}},
    {"中吉", "火风鼎", 0x2E, 4u, "天风姤", {"读书破万卷下笔", "如有神助灵感来", "鼎中自有千秋味", "慢慢熬煮出真章"}},
    {"中吉", "水风井", 0x16, 4u, "地风升", {"整理房间清杂物", "清爽了运气也顺", "井水清清照人影", "心明眼亮事事顺"}},
    {"中吉", "泽雷随", 0x19, 0u, "泽地萃", {"一首老歌入耳来", "心情跟着亮起来", "随缘随喜随心走", "自在逍遥乐无边"}},
    {"中吉", "泽山咸", 0x1C, 0u, "泽火革", {"朋友闲聊三两句", "解开心中一个结", "心有灵犀一点通", "话到嘴边笑先来"}},
    {"中吉", "地雷复", 0x01, 0u, "坤为地", {"多喝热水早出门", "路上会遇小惊喜", "一阳来复春将至", "旧事翻篇新页开"}},
    {"中吉", "风山渐", 0x34, 2u, "风地观", {"一步一个脚印走", "积累多了自成路", "鸿雁渐进有次序", "不急不躁稳稳行"}},
    {"中吉", "雷火丰", 0x0D, 1u, "雷天大壮", {"阳光洒满小阳台", "浇浇花草发发呆", "丰年自有丰年乐", "心宽体胖笑哈哈"}},
    {"中吉", "水火既济", 0x15, 1u, "水天需", {"今日宜把事做完", "明日自有明日福", "事事有着落安心", "功成不必在我身"}},
    {"中吉", "风泽中孚", 0x33, 2u, "风天小畜", {"微笑待人好运来", "你的福气会传染", "以诚待人人亦诚", "心心相印路好走"}},
    {"中吉", "风地观", 0x30, 1u, "风水涣", {"翻开一本书看看", "不用多收获就好", "观山观水观自在", "眼界开了心就宽"}},
    {"小吉", "风天小畜", 0x37, 1u, "风火家人", {"小小欢喜藏日常", "一杯热茶暖心房", "积少成多是智慧", "慢慢攒下小确幸"}},
    {"小吉", "山雷颐", 0x21, 3u, "火雷噬嗑", {"热乎饭菜暖身体", "身体暖了事就顺", "细嚼慢咽养精神", "吃好睡好福气到"}},
    {"小吉", "火雷噬嗑", 0x29, 2u, "离为火", {"出门记得带把伞", "天气说变就变天", "有备无患心不慌", "小小准备大安心"}},
    {"小吉", "山火贲", 0x25, 1u, "山天大畜", {"放下手机半小时", "陪陪身边的人吧", "朴素之中见真情", "陪伴是最长情"}},
    {"小吉", "山天大畜", 0x27, 3u, "火天大有", {"今天适合做计划", "不适合赶工催命", "蓄势待发不着急", "磨刀不误砍柴工"}},
    {"小吉", "天泽履", 0x3B, 2u, "乾为天", {"平平常常也是福", "按部就班过一天", "脚踏实地走稳路", "步步平安步步福"}},
    {"小吉", "天火同人", 0x3D, 1u, "乾为天", {"给自己留点空闲", "什么都不做也好", "与人同乐乐更乐", "分享快乐双倍甜"}},
    {"小吉", "泽地萃", 0x18, 2u, "泽山咸", {"早点回家吃晚饭", "家人等你开饭啦", "团聚就是好福气", "灯火可亲人可亲"}},
    {"小吉", "风水涣", 0x32, 1u, "风地观", {"三个小小愉快事", "记下来就是好运", "烦恼随风散去吧", "心里只留小欢喜"}},
    {"小吉", "水泽节", 0x13, 1u, "水雷屯", {"慢慢走路慢慢看", "风景都在路上呢", "知足常乐心自安", "节制之中有自由"}},
};

static const char *const s_foods[MUSE_PET_FOOD_COUNT] = {
    "米饭", "蛋糕", "咖啡",
};

uint32_t muse_pet_fortune_count(void)
{
    return MUSE_PET_FORTUNES;
}

const char *muse_pet_fortune_grade(uint32_t index)
{
    return index < MUSE_PET_FORTUNES ? s_cards[index].grade : NULL;
}

const char *muse_pet_fortune_gua_name(uint32_t index)
{
    return index < MUSE_PET_FORTUNES ? s_cards[index].gua_name : NULL;
}

const char *muse_pet_fortune_bian_name(uint32_t index)
{
    return index < MUSE_PET_FORTUNES ? s_cards[index].bian_name : NULL;
}

const char *muse_pet_fortune_line(uint32_t index, uint32_t line)
{
    return (index < MUSE_PET_FORTUNES && line < 4) ? s_cards[index].lines[line] : NULL;
}

uint8_t muse_pet_fortune_yao_mask(uint32_t index)
{
    return index < MUSE_PET_FORTUNES ? s_cards[index].yao_mask : 0;
}

uint8_t muse_pet_fortune_dong_yao(uint32_t index)
{
    return index < MUSE_PET_FORTUNES ? s_cards[index].dong_yao : 0;
}

const char *muse_pet_food_name(uint32_t index)
{
    return index < MUSE_PET_FOOD_COUNT ? s_foods[index] : NULL;
}
