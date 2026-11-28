
enum plugin_status plugin_start(const void *parameter)
{
    (void)parameter;
    MENUITEM_STRINGLIST(start, ID2P(LANG_APP_BATTERY_BENCH), NULL,
                        ID2P(LANG_ROCK_LOG_START), ID2P(LANG_MENU_QUIT));
    MENUITEM_STRINGLIST(stop, ID2P(LANG_APP_BATTERY_BENCH), NULL,
                        ID2P(LANG_ROCK_LOG_STOP), ID2P(LANG_MENU_QUIT));

    bool running = rb->rock_battery_bench_running();
    int selection = 0;
    int item = rb->do_menu(running ? &stop : &start, &selection, NULL, false);
    if (item == MENU_ATTACHED_USB)
        return PLUGIN_USB_CONNECTED;
    if (item != 0)
        return PLUGIN_OK;

    bool ok = running ? rb->rock_battery_bench_stop() :
                        rb->rock_battery_bench_start();
    rb->splash(HZ, ok ? rb->str(LANG_ROCK_BATTERY_LOG) :
                        rb->str(LANG_ROCK_BATTERY_LOG_ERROR));
    return ok ? PLUGIN_OK : PLUGIN_ERROR;
}
