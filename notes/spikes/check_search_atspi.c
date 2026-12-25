/* en: Inspect the application's exported AT-SPI tree from a separate process.
   zh_CN: 在独立进程中检查应用导出的 AT-SPI 树。 */
#include <atspi/atspi.h>
#include <stdio.h>

static int expected_rows(void)
{
    return g_getenv("TONEFERRY_TEST_LONG_HISTORY") ? 5 : 2;
}

static gboolean match(AtspiAccessible *node, const char *expected, int row)
{
    g_autofree char *name = atspi_accessible_get_name(node, NULL);
    /* en: Both pages export a recent list. Only accept the visible list and the requested row.
       zh_CN: 两页均导出最近播放列表，只检查可见列表的指定行。 */
    if (row >= 0 && g_strcmp0(name, "Recent plays") == 0 &&
        atspi_accessible_get_role(node, NULL) == ATSPI_ROLE_LIST)
    {
        AtspiStateSet *states = atspi_accessible_get_state_set(node);
        if (!states)
            return FALSE;
        gboolean showing = atspi_state_set_contains(states, ATSPI_STATE_SHOWING);
        g_object_unref(states);
        const int total = atspi_accessible_get_child_count(node, NULL);
        if (!showing || total != expected_rows())
            return FALSE;
        /* en: Keep object paths to correlate stale references with the live page and its rows.
           zh_CN: 记录对象路径，以核对失效引用是否指向当前页面的列表或行。 */
        int visible = 0;
        int selections = 0;
        gboolean matched = FALSE;
        for (int i = 0; i < total; ++i)
        {
            AtspiAccessible *item = atspi_accessible_get_child_at_index(node, i, NULL);
            if (!item)
                return FALSE;
            AtspiStateSet *state = atspi_accessible_get_state_set(item);
            gboolean shown = state && atspi_state_set_contains(state, ATSPI_STATE_SHOWING);
            gboolean selected = state && atspi_state_set_contains(state, ATSPI_STATE_SELECTED);
            g_clear_object(&state);
            visible += shown;
            selections += selected;
            printf("index=%d showing=%d selected=%d path=%s\n", i, shown, selected, ATSPI_OBJECT(item)->path);
            if (i == row)
            {
                g_autofree char *title = atspi_accessible_get_name(item, NULL);
                AtspiRole role = atspi_accessible_get_role(item, NULL);
                matched = shown && selected && role == ATSPI_ROLE_LIST_ITEM && g_strcmp0(title, expected) == 0;
                printf("row=%d role=%d title=%s\n", row, role, title ? title : "(null)");
            }
            g_object_unref(item);
        }
        printf("list=%s total=%d showing=%d\n", ATSPI_OBJECT(node)->path, total, visible);
        return matched && selections == 1;
    }
    if (row < 0 && g_strcmp0(name, "搜索本地音乐") == 0)
    {
        AtspiText *text = atspi_accessible_get_text_iface(node);
        if (!text)
            return FALSE;
        g_autofree char *value = atspi_text_get_text(text, 0, -1, NULL);
        g_object_unref(text);
        AtspiStateSet *states = atspi_accessible_get_state_set(node);
        if (!states)
            return FALSE;
        gboolean focused = atspi_state_set_contains(states, ATSPI_STATE_FOCUSED);
        g_object_unref(states);
        printf("name=%s text=%s focused=%d\n", name, value ? value : "(null)", focused);
        return focused && g_strcmp0(value, expected) == 0;
    }
    int count = atspi_accessible_get_child_count(node, NULL);
    for (int i = 0; i < count; ++i)
    {
        AtspiAccessible *child = atspi_accessible_get_child_at_index(node, i, NULL);
        if (!child)
            continue;
        gboolean found = match(child, expected, row);
        g_object_unref(child);
        if (found)
            return TRUE;
    }
    return FALSE;
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4)
        return 2;
    int row = -1;
    if (argc == 4)
    {
        if (argv[3][0] < '0' || argv[3][0] >= '0' + expected_rows() || argv[3][1])
            return 2;
        row = argv[3][0] - '0';
    }
    if (atspi_init() != 0)
        return 2;
    guint pid = g_ascii_strtoull(argv[1], NULL, 10);
    AtspiAccessible *root = atspi_get_desktop(0);
    if (!root)
    {
        atspi_exit();
        return 2;
    }
    gboolean found = FALSE;
    int count = atspi_accessible_get_child_count(root, NULL);
    for (int i = 0; i < count && !found; ++i)
    {
        AtspiAccessible *app = atspi_accessible_get_child_at_index(root, i, NULL);
        if (!app)
            continue;
        if (atspi_accessible_get_process_id(app, NULL) == pid)
            found = match(app, argv[2], row);
        g_object_unref(app);
    }
    g_object_unref(root);
    atspi_exit();
    return found ? 0 : 1;
}
