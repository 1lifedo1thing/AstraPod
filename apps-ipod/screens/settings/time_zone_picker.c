/* AstraPod Settings > Date & Time > Time Zone. GPL version 2 or later. */
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "lang.h"
#include "settings/settings.h"
#include "string-extra.h"
#include "system.h"
#include "system/time_zone.h"
#include "system/time_zone_catalog.h"
#include "ui/scene.h"
#include "widgets/list.h"
#include "widgets/menu.h"

static const struct {
    const char *key;
    int lang_id;
} regions[] = {
    { "Etc", -1 },
    { "Africa", LANG_EXTRAS_CLOCK_AFRICA },
    { "America", LANG_TIME_ZONE_AMERICA },
    { "Antarctica", LANG_TIME_ZONE_ANTARCTICA },
    { "Asia", LANG_EXTRAS_CLOCK_ASIA },
    { "Atlantic", LANG_EXTRAS_CLOCK_ATLANTIC },
    { "Australia", LANG_EXTRAS_CLOCK_AUSTRALIA },
    { "Europe", LANG_EXTRAS_CLOCK_EUROPE },
    { "Indian", LANG_TIME_ZONE_INDIAN },
    { "Pacific", LANG_EXTRAS_CLOCK_PACIFIC },
};

/* Display labels are keyed by IANA name so catalog updates cannot shift them. */
static const struct {
    const char *key;
    int lang_id;
} city_labels[] = {
    { "Africa/Abidjan", LANG_CITY_ABIDJAN },
    { "Africa/Algiers", LANG_CITY_ALGIERS },
    { "Africa/Bissau", LANG_CITY_BISSAU },
    { "Africa/Cairo", LANG_CITY_CAIRO },
    { "Africa/Casablanca", LANG_CITY_CASABLANCA },
    { "Africa/Ceuta", LANG_CITY_CEUTA },
    { "Africa/El_Aaiun", LANG_CITY_EL_AAIUN },
    { "Africa/Johannesburg", LANG_CITY_JOHANNESBURG },
    { "Africa/Juba", LANG_CITY_JUBA },
    { "Africa/Khartoum", LANG_CITY_KHARTOUM },
    { "Africa/Lagos", LANG_CITY_LAGOS },
    { "Africa/Maputo", LANG_CITY_MAPUTO },
    { "Africa/Monrovia", LANG_CITY_MONROVIA },
    { "Africa/Nairobi", LANG_CITY_NAIROBI },
    { "Africa/Ndjamena", LANG_CITY_NDJAMENA },
    { "Africa/Sao_Tome", LANG_CITY_SAO_TOME },
    { "Africa/Tripoli", LANG_CITY_TRIPOLI },
    { "Africa/Tunis", LANG_CITY_TUNIS },
    { "Africa/Windhoek", LANG_CITY_WINDHOEK },
    { "America/Adak", LANG_CITY_ADAK },
    { "America/Anchorage", LANG_CITY_ANCHORAGE },
    { "America/Araguaina", LANG_CITY_ARAGUAINA },
    { "America/Argentina/Buenos_Aires", LANG_CITY_BUENOS_AIRES },
    { "America/Argentina/Catamarca", LANG_CITY_CATAMARCA },
    { "America/Argentina/Cordoba", LANG_CITY_CORDOBA },
    { "America/Argentina/Jujuy", LANG_CITY_JUJUY },
    { "America/Argentina/La_Rioja", LANG_CITY_LA_RIOJA },
    { "America/Argentina/Mendoza", LANG_CITY_MENDOZA },
    { "America/Argentina/Rio_Gallegos", LANG_CITY_RIO_GALLEGOS },
    { "America/Argentina/Salta", LANG_CITY_SALTA },
    { "America/Argentina/San_Juan", LANG_CITY_SAN_JUAN },
    { "America/Argentina/San_Luis", LANG_CITY_SAN_LUIS },
    { "America/Argentina/Tucuman", LANG_CITY_TUCUMAN },
    { "America/Argentina/Ushuaia", LANG_CITY_USHUAIA },
    { "America/Asuncion", LANG_CITY_ASUNCION },
    { "America/Bahia", LANG_CITY_BAHIA },
    { "America/Bahia_Banderas", LANG_CITY_BAHIA_BANDERAS },
    { "America/Barbados", LANG_CITY_BARBADOS },
    { "America/Belem", LANG_CITY_BELEM },
    { "America/Belize", LANG_CITY_BELIZE },
    { "America/Boa_Vista", LANG_CITY_BOA_VISTA },
    { "America/Bogota", LANG_CITY_BOGOTA },
    { "America/Boise", LANG_CITY_BOISE },
    { "America/Cambridge_Bay", LANG_CITY_CAMBRIDGE_BAY },
    { "America/Campo_Grande", LANG_CITY_CAMPO_GRANDE },
    { "America/Cancun", LANG_CITY_CANCUN },
    { "America/Caracas", LANG_CITY_CARACAS },
    { "America/Cayenne", LANG_CITY_CAYENNE },
    { "America/Chicago", LANG_CITY_CHICAGO },
    { "America/Chihuahua", LANG_CITY_CHIHUAHUA },
    { "America/Ciudad_Juarez", LANG_CITY_CIUDAD_JUAREZ },
    { "America/Costa_Rica", LANG_CITY_COSTA_RICA },
    { "America/Coyhaique", LANG_CITY_COYHAIQUE },
    { "America/Cuiaba", LANG_CITY_CUIABA },
    { "America/Danmarkshavn", LANG_CITY_DANMARKSHAVN },
    { "America/Dawson", LANG_CITY_DAWSON },
    { "America/Dawson_Creek", LANG_CITY_DAWSON_CREEK },
    { "America/Denver", LANG_CITY_DENVER },
    { "America/Detroit", LANG_CITY_DETROIT },
    { "America/Edmonton", LANG_CITY_EDMONTON },
    { "America/Eirunepe", LANG_CITY_EIRUNEPE },
    { "America/El_Salvador", LANG_CITY_EL_SALVADOR },
    { "America/Fort_Nelson", LANG_CITY_FORT_NELSON },
    { "America/Fortaleza", LANG_CITY_FORTALEZA },
    { "America/Glace_Bay", LANG_CITY_GLACE_BAY },
    { "America/Goose_Bay", LANG_CITY_GOOSE_BAY },
    { "America/Grand_Turk", LANG_CITY_GRAND_TURK },
    { "America/Guatemala", LANG_CITY_GUATEMALA },
    { "America/Guayaquil", LANG_CITY_GUAYAQUIL },
    { "America/Guyana", LANG_CITY_GUYANA },
    { "America/Halifax", LANG_CITY_HALIFAX },
    { "America/Havana", LANG_CITY_HAVANA },
    { "America/Hermosillo", LANG_CITY_HERMOSILLO },
    { "America/Indiana/Indianapolis", LANG_CITY_INDIANAPOLIS },
    { "America/Indiana/Knox", LANG_CITY_KNOX },
    { "America/Indiana/Marengo", LANG_CITY_MARENGO },
    { "America/Indiana/Petersburg", LANG_CITY_PETERSBURG },
    { "America/Indiana/Tell_City", LANG_CITY_TELL_CITY },
    { "America/Indiana/Vevay", LANG_CITY_VEVAY },
    { "America/Indiana/Vincennes", LANG_CITY_VINCENNES },
    { "America/Indiana/Winamac", LANG_CITY_WINAMAC },
    { "America/Inuvik", LANG_CITY_INUVIK },
    { "America/Iqaluit", LANG_CITY_IQALUIT },
    { "America/Jamaica", LANG_CITY_JAMAICA },
    { "America/Juneau", LANG_CITY_JUNEAU },
    { "America/Kentucky/Louisville", LANG_CITY_LOUISVILLE },
    { "America/Kentucky/Monticello", LANG_CITY_MONTICELLO },
    { "America/La_Paz", LANG_CITY_LA_PAZ },
    { "America/Lima", LANG_CITY_LIMA },
    { "America/Los_Angeles", LANG_CITY_LOS_ANGELES },
    { "America/Maceio", LANG_CITY_MACEIO },
    { "America/Managua", LANG_CITY_MANAGUA },
    { "America/Manaus", LANG_CITY_MANAUS },
    { "America/Martinique", LANG_CITY_MARTINIQUE },
    { "America/Matamoros", LANG_CITY_MATAMOROS },
    { "America/Mazatlan", LANG_CITY_MAZATLAN },
    { "America/Menominee", LANG_CITY_MENOMINEE },
    { "America/Merida", LANG_CITY_MERIDA },
    { "America/Metlakatla", LANG_CITY_METLAKATLA },
    { "America/Mexico_City", LANG_CITY_MEXICO_CITY },
    { "America/Miquelon", LANG_CITY_MIQUELON },
    { "America/Moncton", LANG_CITY_MONCTON },
    { "America/Monterrey", LANG_CITY_MONTERREY },
    { "America/Montevideo", LANG_CITY_MONTEVIDEO },
    { "America/New_York", LANG_CITY_NEW_YORK },
    { "America/Nome", LANG_CITY_NOME },
    { "America/Noronha", LANG_CITY_NORONHA },
    { "America/North_Dakota/Beulah", LANG_CITY_BEULAH },
    { "America/North_Dakota/Center", LANG_CITY_CENTER },
    { "America/North_Dakota/New_Salem", LANG_CITY_NEW_SALEM },
    { "America/Nuuk", LANG_CITY_NUUK },
    { "America/Ojinaga", LANG_CITY_OJINAGA },
    { "America/Panama", LANG_CITY_PANAMA },
    { "America/Paramaribo", LANG_CITY_PARAMARIBO },
    { "America/Phoenix", LANG_CITY_PHOENIX },
    { "America/Port-au-Prince", LANG_CITY_PORT_AU_PRINCE },
    { "America/Porto_Velho", LANG_CITY_PORTO_VELHO },
    { "America/Puerto_Rico", LANG_CITY_PUERTO_RICO },
    { "America/Punta_Arenas", LANG_CITY_PUNTA_ARENAS },
    { "America/Rankin_Inlet", LANG_CITY_RANKIN_INLET },
    { "America/Recife", LANG_CITY_RECIFE },
    { "America/Regina", LANG_CITY_REGINA },
    { "America/Resolute", LANG_CITY_RESOLUTE },
    { "America/Rio_Branco", LANG_CITY_RIO_BRANCO },
    { "America/Santarem", LANG_CITY_SANTAREM },
    { "America/Santiago", LANG_CITY_SANTIAGO },
    { "America/Santo_Domingo", LANG_CITY_SANTO_DOMINGO },
    { "America/Sao_Paulo", LANG_CITY_SAO_PAULO },
    { "America/Scoresbysund", LANG_CITY_SCORESBYSUND },
    { "America/Sitka", LANG_CITY_SITKA },
    { "America/St_Johns", LANG_CITY_ST_JOHN_S },
    { "America/Swift_Current", LANG_CITY_SWIFT_CURRENT },
    { "America/Tegucigalpa", LANG_CITY_TEGUCIGALPA },
    { "America/Thule", LANG_CITY_THULE },
    { "America/Tijuana", LANG_CITY_TIJUANA },
    { "America/Toronto", LANG_CITY_TORONTO },
    { "America/Vancouver", LANG_CITY_VANCOUVER },
    { "America/Whitehorse", LANG_CITY_WHITEHORSE },
    { "America/Winnipeg", LANG_CITY_WINNIPEG },
    { "America/Yakutat", LANG_CITY_YAKUTAT },
    { "Antarctica/Casey", LANG_CITY_CASEY },
    { "Antarctica/Davis", LANG_CITY_DAVIS },
    { "Antarctica/Macquarie", LANG_CITY_MACQUARIE },
    { "Antarctica/Mawson", LANG_CITY_MAWSON },
    { "Antarctica/Palmer", LANG_CITY_PALMER },
    { "Antarctica/Rothera", LANG_CITY_ROTHERA },
    { "Antarctica/Troll", LANG_CITY_TROLL },
    { "Antarctica/Vostok", LANG_CITY_VOSTOK },
    { "Asia/Almaty", LANG_CITY_ALMATY },
    { "Asia/Amman", LANG_CITY_AMMAN },
    { "Asia/Anadyr", LANG_CITY_ANADYR },
    { "Asia/Aqtau", LANG_CITY_AQTAU },
    { "Asia/Aqtobe", LANG_CITY_AQTOBE },
    { "Asia/Ashgabat", LANG_CITY_ASHGABAT },
    { "Asia/Atyrau", LANG_CITY_ATYRAU },
    { "Asia/Baghdad", LANG_CITY_BAGHDAD },
    { "Asia/Baku", LANG_CITY_BAKU },
    { "Asia/Bangkok", LANG_CITY_BANGKOK },
    { "Asia/Barnaul", LANG_CITY_BARNAUL },
    { "Asia/Beirut", LANG_CITY_BEIRUT },
    { "Asia/Bishkek", LANG_CITY_BISHKEK },
    { "Asia/Chita", LANG_CITY_CHITA },
    { "Asia/Colombo", LANG_CITY_COLOMBO },
    { "Asia/Damascus", LANG_CITY_DAMASCUS },
    { "Asia/Dhaka", LANG_CITY_DHAKA },
    { "Asia/Dili", LANG_CITY_DILI },
    { "Asia/Dubai", LANG_CITY_DUBAI },
    { "Asia/Dushanbe", LANG_CITY_DUSHANBE },
    { "Asia/Famagusta", LANG_CITY_FAMAGUSTA },
    { "Asia/Gaza", LANG_CITY_GAZA },
    { "Asia/Hebron", LANG_CITY_HEBRON },
    { "Asia/Ho_Chi_Minh", LANG_CITY_THANH_PHO_HO_CHI_MINH },
    { "Asia/Hong_Kong", LANG_CITY_HONG_KONG },
    { "Asia/Hovd", LANG_CITY_HOVD },
    { "Asia/Irkutsk", LANG_CITY_IRKUTSK },
    { "Asia/Jakarta", LANG_CITY_JAKARTA },
    { "Asia/Jayapura", LANG_CITY_JAYAPURA },
    { "Asia/Jerusalem", LANG_CITY_JERUSALEM },
    { "Asia/Kabul", LANG_CITY_KABUL },
    { "Asia/Kamchatka", LANG_CITY_KAMCHATKA },
    { "Asia/Karachi", LANG_CITY_KARACHI },
    { "Asia/Kathmandu", LANG_CITY_KATMANDU },
    { "Asia/Khandyga", LANG_CITY_KHANDYGA },
    { "Asia/Kolkata", LANG_CITY_KOLKATA_CALCUTTA },
    { "Asia/Krasnoyarsk", LANG_CITY_KRASNOYARSK },
    { "Asia/Kuching", LANG_CITY_KUCHING },
    { "Asia/Macau", LANG_CITY_MACAU },
    { "Asia/Magadan", LANG_CITY_MAGADAN },
    { "Asia/Makassar", LANG_CITY_MAKASSAR },
    { "Asia/Manila", LANG_CITY_MANILA },
    { "Asia/Nicosia", LANG_CITY_NICOSIA },
    { "Asia/Novokuznetsk", LANG_CITY_NOVOKUZNETSK },
    { "Asia/Novosibirsk", LANG_CITY_NOVOSIBIRSK },
    { "Asia/Omsk", LANG_CITY_OMSK },
    { "Asia/Oral", LANG_CITY_ORAL },
    { "Asia/Pontianak", LANG_CITY_PONTIANAK },
    { "Asia/Pyongyang", LANG_CITY_PYONGYANG },
    { "Asia/Qatar", LANG_CITY_QATAR },
    { "Asia/Qostanay", LANG_CITY_QOSTANAY },
    { "Asia/Qyzylorda", LANG_CITY_QYZYLORDA },
    { "Asia/Riyadh", LANG_CITY_RIYADH },
    { "Asia/Sakhalin", LANG_CITY_SAKHALIN },
    { "Asia/Samarkand", LANG_CITY_SAMARKAND },
    { "Asia/Seoul", LANG_CITY_SEOUL },
    { "Asia/Shanghai", LANG_CITY_SHANGHAI },
    { "Asia/Singapore", LANG_CITY_SINGAPORE },
    { "Asia/Srednekolymsk", LANG_CITY_SREDNEKOLYMSK },
    { "Asia/Taipei", LANG_CITY_TAIPEI },
    { "Asia/Tashkent", LANG_CITY_TASHKENT },
    { "Asia/Tbilisi", LANG_CITY_TBILISI },
    { "Asia/Tehran", LANG_CITY_TEHRAN },
    { "Asia/Thimphu", LANG_CITY_THIMPHU },
    { "Asia/Tokyo", LANG_CITY_TOKYO },
    { "Asia/Tomsk", LANG_CITY_TOMSK },
    { "Asia/Ulaanbaatar", LANG_CITY_ULAANBAATAR },
    { "Asia/Urumqi", LANG_CITY_URUMQI },
    { "Asia/Ust-Nera", LANG_CITY_UST_NERA },
    { "Asia/Vladivostok", LANG_CITY_VLADIVOSTOK },
    { "Asia/Yakutsk", LANG_CITY_YAKUTSK },
    { "Asia/Yangon", LANG_CITY_RANGOON },
    { "Asia/Yekaterinburg", LANG_CITY_YEKATERINBURG },
    { "Asia/Yerevan", LANG_CITY_YEREVAN },
    { "Atlantic/Azores", LANG_CITY_AZORES },
    { "Atlantic/Bermuda", LANG_CITY_BERMUDA },
    { "Atlantic/Canary", LANG_CITY_CANARY },
    { "Atlantic/Cape_Verde", LANG_CITY_CAPE_VERDE },
    { "Atlantic/Faroe", LANG_CITY_FAROE },
    { "Atlantic/Madeira", LANG_CITY_MADEIRA },
    { "Atlantic/South_Georgia", LANG_CITY_SOUTH_GEORGIA },
    { "Atlantic/Stanley", LANG_CITY_STANLEY },
    { "Australia/Adelaide", LANG_CITY_ADELAIDE },
    { "Australia/Brisbane", LANG_CITY_BRISBANE },
    { "Australia/Broken_Hill", LANG_CITY_BROKEN_HILL },
    { "Australia/Darwin", LANG_CITY_DARWIN },
    { "Australia/Eucla", LANG_CITY_EUCLA },
    { "Australia/Hobart", LANG_CITY_HOBART },
    { "Australia/Lindeman", LANG_CITY_LINDEMAN },
    { "Australia/Lord_Howe", LANG_CITY_LORD_HOWE },
    { "Australia/Melbourne", LANG_CITY_MELBOURNE },
    { "Australia/Perth", LANG_CITY_PERTH },
    { "Australia/Sydney", LANG_CITY_SYDNEY },
    { "Europe/Andorra", LANG_CITY_ANDORRA },
    { "Europe/Astrakhan", LANG_CITY_ASTRAKHAN },
    { "Europe/Athens", LANG_CITY_ATHENS },
    { "Europe/Belgrade", LANG_CITY_BELGRADE },
    { "Europe/Berlin", LANG_CITY_BERLIN },
    { "Europe/Brussels", LANG_CITY_BRUSSELS },
    { "Europe/Bucharest", LANG_CITY_BUCHAREST },
    { "Europe/Budapest", LANG_CITY_BUDAPEST },
    { "Europe/Chisinau", LANG_CITY_CHISINAU },
    { "Europe/Dublin", LANG_CITY_DUBLIN },
    { "Europe/Gibraltar", LANG_CITY_GIBRALTAR },
    { "Europe/Helsinki", LANG_CITY_HELSINKI },
    { "Europe/Istanbul", LANG_CITY_ISTANBUL },
    { "Europe/Kaliningrad", LANG_CITY_KALININGRAD },
    { "Europe/Kirov", LANG_CITY_KIROV },
    { "Europe/Kyiv", LANG_CITY_KIEV },
    { "Europe/Lisbon", LANG_CITY_LISBON },
    { "Europe/London", LANG_CITY_LONDON },
    { "Europe/Madrid", LANG_CITY_MADRID },
    { "Europe/Malta", LANG_CITY_MALTA },
    { "Europe/Minsk", LANG_CITY_MINSK },
    { "Europe/Moscow", LANG_CITY_MOSCOW },
    { "Europe/Paris", LANG_CITY_PARIS },
    { "Europe/Prague", LANG_CITY_PRAGUE },
    { "Europe/Riga", LANG_CITY_RIGA },
    { "Europe/Rome", LANG_CITY_ROMA_ROME },
    { "Europe/Samara", LANG_CITY_SAMARA },
    { "Europe/Saratov", LANG_CITY_SARATOV },
    { "Europe/Simferopol", LANG_CITY_SIMFEROPOL },
    { "Europe/Sofia", LANG_CITY_SOFIA },
    { "Europe/Tallinn", LANG_CITY_TALLINN },
    { "Europe/Tirane", LANG_CITY_TIRANE },
    { "Europe/Ulyanovsk", LANG_CITY_ULYANOVSK },
    { "Europe/Vienna", LANG_CITY_VIENNA },
    { "Europe/Vilnius", LANG_CITY_VILNIUS },
    { "Europe/Volgograd", LANG_CITY_VOLGOGRAD },
    { "Europe/Warsaw", LANG_CITY_WARSAW },
    { "Europe/Zurich", LANG_CITY_ZURICH },
    { "Indian/Chagos", LANG_CITY_CHAGOS },
    { "Indian/Maldives", LANG_CITY_MALDIVES },
    { "Indian/Mauritius", LANG_CITY_MAURITIUS },
    { "Pacific/Apia", LANG_CITY_APIA },
    { "Pacific/Auckland", LANG_CITY_AUCKLAND },
    { "Pacific/Bougainville", LANG_CITY_BOUGAINVILLE },
    { "Pacific/Chatham", LANG_CITY_CHATHAM },
    { "Pacific/Easter", LANG_CITY_EASTER },
    { "Pacific/Efate", LANG_CITY_EFATE },
    { "Pacific/Fakaofo", LANG_CITY_FAKAOFO },
    { "Pacific/Fiji", LANG_CITY_FIJI },
    { "Pacific/Galapagos", LANG_CITY_GALAPAGOS },
    { "Pacific/Gambier", LANG_CITY_GAMBIER },
    { "Pacific/Guadalcanal", LANG_CITY_GUADALCANAL },
    { "Pacific/Guam", LANG_CITY_GUAM },
    { "Pacific/Honolulu", LANG_CITY_HONOLULU },
    { "Pacific/Kanton", LANG_CITY_KANTON },
    { "Pacific/Kiritimati", LANG_CITY_KIRITIMATI },
    { "Pacific/Kosrae", LANG_CITY_KOSRAE },
    { "Pacific/Kwajalein", LANG_CITY_KWAJALEIN },
    { "Pacific/Marquesas", LANG_CITY_MARQUESAS },
    { "Pacific/Nauru", LANG_CITY_NAURU },
    { "Pacific/Niue", LANG_CITY_NIUE },
    { "Pacific/Norfolk", LANG_CITY_NORFOLK },
    { "Pacific/Noumea", LANG_CITY_NOUMEA },
    { "Pacific/Pago_Pago", LANG_CITY_PAGO_PAGO },
    { "Pacific/Palau", LANG_CITY_PALAU },
    { "Pacific/Pitcairn", LANG_CITY_PITCAIRN },
    { "Pacific/Port_Moresby", LANG_CITY_PORT_MORESBY },
    { "Pacific/Rarotonga", LANG_CITY_RAROTONGA },
    { "Pacific/Tahiti", LANG_CITY_TAHITI },
    { "Pacific/Tarawa", LANG_CITY_TARAWA },
    { "Pacific/Tongatapu", LANG_CITY_TONGATAPU },
};

static int zone_region(const char *name)
{
    const char *slash = strchr(name, '/');
    if (slash)
        for (unsigned i = 0; i < ARRAYLEN(regions); i++)
            if (slash - name == (int)strlen(regions[i].key) &&
                !strncmp(name, regions[i].key, slash - name))
                return i;
    return -1;
}

static const char *region_title(int region)
{
    if (region == 0)
        return "UTC";
    return str(regions[region].lang_id);
}

static const char *region_name(int i, void *data, char *buf, size_t size)
{
    (void)data;
    (void)buf;
    (void)size;
    return region_title(i);
}

struct city_list {
    int region, count;
    int selected;
    int indices[384]; /* America is the largest picker region. */
};

static const char *city_name(int item, void *data, char *buf, size_t size)
{
    const struct city_list *list = data;
    const char *name = time_zone_name(list->indices[item], true);
    int lo = 0, hi = ARRAYLEN(city_labels);
    while (lo < hi)
    {
        int mid = (lo + hi) / 2;
        int cmp = strcmp(name, city_labels[mid].key);
        if (cmp == 0)
            return str(city_labels[mid].lang_id);
        if (cmp > 0)
            lo = mid + 1;
        else
            hi = mid;
    }

    /* Show the city from newer IANA IDs while their translations are pending. */
    strlcpy(buf, strrchr(name, '/') + 1, size);
    for (char *p = buf; *p; p++)
        if (*p == '_')
            *p = ' ';
    return buf;
}

static void fill_cities(struct city_list *list)
{
    list->count = list->selected = 0;
    size_t len = strcspn(global_settings.time_zone, "|");
    for (int i = 0; i < time_zone_count(); i++)
    {
        const char *name = time_zone_name(i, true);
        if (!name || zone_region(name) != list->region)
            continue;
        if (strlen(name) == len && !strncmp(name, global_settings.time_zone, len))
            list->selected = list->count;
        list->indices[list->count++] = i;
    }
}

int time_zone_picker(void)
{
    struct simplelist_info info;
    static struct city_list cities;
    struct ui_scene scene = {0};
    int region = zone_region(global_settings.time_zone);
    if (region < 0)
        region = 0;

    ui_scene_open_page(&scene, "time-zone-regions");
    bool usb = false;
    const char *chosen = NULL;
    while (!usb && !chosen)
    {
        simplelist_info_init(&info, str(LANG_FRUIT_TIME_ZONE),
                             ARRAYLEN(regions), NULL);
        info.fruit_nav = true;
        info.get_name = region_name;
        info.selection = region;
        usb = simplelist_show_list(&info);
        if (usb || info.selection < 0)
            break;
        region = info.selection;
        if (region == 0)
        {
            chosen = TIME_ZONE_DEFAULT;
            break;
        }

        cities.region = region;
        fill_cities(&cities);
        simplelist_info_init(&info, (char *)region_title(region),
                             cities.count, &cities);
        info.fruit_nav = true;
        info.get_name = city_name;
        info.selection = cities.selected;
        struct ui_scene page = {0};
        ui_scene_open_page(&page, "time-zone-cities");
        usb = simplelist_show_list(&info);
        ui_scene_close_modal(&page, !usb, "time-zone-cities-back");
        if (!usb && info.selection >= 0)
            chosen = time_zone_name(cities.indices[info.selection], true);
    }
    if (chosen)
    {
        char value[TIME_ZONE_NAME_SIZE];
        strlcpy(value, chosen, sizeof(value));
        time_zone_cfg_load(global_settings.time_zone, value);
        settings_save();
    }
    ui_scene_close_modal(&scene, !usb, "time-zone-back");
    return usb ? MENU_ATTACHED_USB : 0;
}
