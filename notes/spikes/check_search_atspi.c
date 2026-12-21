/* en: Inspect the application's exported AT-SPI tree from a separate process.
   zh_CN: 在独立进程中检查应用导出的 AT-SPI 树。 */
#include <atspi/atspi.h>
#include <stdio.h>

static gboolean match(AtspiAccessible *node, const char *expected)
{
    g_autofree char *name = atspi_accessible_get_name(node, NULL);
    if (g_strcmp0(name, "搜索本地音乐") == 0)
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
        gboolean found = match(child, expected);
        g_object_unref(child);
        if (found)
            return TRUE;
    }
    return FALSE;
}

int main(int argc, char **argv)
{
    if (argc != 3 || atspi_init() != 0)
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
            found = match(app, argv[2]);
        g_object_unref(app);
    }
    g_object_unref(root);
    atspi_exit();
    return found ? 0 : 1;
}
