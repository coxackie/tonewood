#include "equalizer.h"
#include <math.h>

void response_add(struct response *r, enum shape type, double hz, double gain, double q)
{
    if (gain != 0 || !has_gain(type)) {
        g_assert(r->count < (int)G_N_ELEMENTS(r->bands));
        r->bands[r->count++] = (struct band){ type, tan(G_PI * hz / r->rate), pow(10, gain / 40), q };
    }
}

static double square(double x)
{
    return x * x;
}

/* Evaluate the squared magnitudes of the bilinear-warped prototypes.
 * Cascaded bands add in dB, including their overlap at each centre. */
double response_db(const struct response *r, double hz)
{
    double w = tan(G_PI * hz / r->rate), db = 0;
    for (int i = 0; i < r->count; i++) {
        const struct band *b = &r->bands[i];
        double x = b->type == HIGH_SHELF ? b->centre / w : w / b->centre;
        double a = b->a, slope = x / b->q;
        double base = square(1 - x * x);
        if (!has_gain(b->type)) {
            double numerator = b->type == HIGH_PASS ? square(x * x) : b->type == LOW_PASS ? 1 : base;
            db += 10 * log10(fmax(1e-30, numerator / (base + square(slope))));
        } else if (b->type == PEAK) {
            db += 10 * log10((base + square(a * slope)) / (base + square(slope / a)));
        } else {
            double common = a * square(slope);
            db += 10 * log10(square(a) * (square(a - x * x) + common) / (square(1 - a * x * x) + common));
        }
    }
    return db;
}

/* The mark and theme padding can shift the trough within its grid cell.
 * The thumb centre travels between the centres of its rounded ends. */
static gboolean trough(GtkGrid *grid, int col, GtkWidget *area, graphene_point_t *centre, double *half)
{
    GtkWidget *scale = gtk_grid_get_child_at(grid, col, 0);
    GdkRectangle rect;
    gtk_range_get_range_rect(GTK_RANGE(scale), &rect);
    *half = (rect.height - rect.width) / 2.0;
    graphene_point_t point = GRAPHENE_POINT_INIT(rect.x + rect.width / 2.0, rect.y + rect.height / 2.0);
    return gtk_widget_compute_point(scale, area, &point, centre);
}

static void caption(cairo_t *cr, PangoLayout *layout, const char *text, double x, double y)
{
    int width, height;
    pango_layout_set_text(layout, text, -1);
    pango_layout_get_pixel_size(layout, &width, &height);
    cairo_move_to(cr, round(x - width / 2.0), round(y - height / 2.0));
    pango_cairo_show_layout(cr, layout);
}

void response_draw(const struct response *r, GtkGrid *graphic, GtkWidget *area, cairo_t *cr)
{
    int width = gtk_widget_get_width(area), height = gtk_widget_get_height(area);
    double left = 54, right = width - 24, mid = (height - 22) / 2.0, half = mid - 9;
    GdkRGBA ink;
    gtk_widget_get_color(gtk_widget_get_parent(area), &ink);
    if (graphic) {
        graphene_point_t first, last;
        if (!trough(graphic, 0, area, &first, &half) || !trough(graphic, 9, area, &last, &half))
            return;
        double octave = (last.x - first.x) / 9;
        left = first.x + octave * log2(20.0 / 31.25);
        right = last.x + octave * log2(20000.0 / 16000);
        mid = first.y;
    } else {
        g_autoptr(PangoLayout) layout = gtk_widget_create_pango_layout(area, NULL);
        ink.alpha = 0.68;
        gdk_cairo_set_source_rgba(cr, &ink);
        caption(cr, layout, "+24", 24, mid - half);
        caption(cr, layout, "0 dB", 24, mid);
        caption(cr, layout, "−24", 24, mid + half);
        caption(cr, layout, "20 Hz", left, height - 13);
        caption(cr, layout, "100", left + (right - left) * log(5) / log(1000), height - 13);
        caption(cr, layout, "1k", left + (right - left) * log(50) / log(1000), height - 13);
        caption(cr, layout, "20k", right, height - 13);
    }
    if (right <= left || half <= 0)
        return;
    cairo_rectangle(cr, left, mid - half, right - left, 2 * half);
    cairo_clip(cr);
    ink.alpha = 0.18;
    gdk_cairo_set_source_rgba(cr, &ink);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, left, floor(mid) + 0.5);
    cairo_line_to(cr, right, floor(mid) + 0.5);
    cairo_stroke(cr);

    /* A narrow notch can fall entirely between pixels. Insert its ideal null
     * below the clip, in frequency order, without oversampling the whole plot. */
    double dips[G_N_ELEMENTS(r->bands)];
    int count = 0;
    for (int i = 0; i < r->count; i++) {
        if (r->bands[i].type != NOTCH) continue;
        double t = log(atan(r->bands[i].centre) * r->rate / (20 * G_PI)) / log(1000);
        int j = count++;
        while (j && dips[j - 1] < t) {
            dips[j] = dips[j - 1];
            j--;
        }
        dips[j] = t;
    }
    double pixels = half / (graphic ? 12 : 24);
    int steps = r->count ? ceil((right - left) * gtk_widget_get_scale_factor(area)) : 1;
    for (int i = 0; i <= steps; i++) {
        double t = (double)i / steps;
        while (count && dips[count - 1] <= t)
            cairo_line_to(cr, left + dips[--count] * (right - left), mid + 2 * half);
        double db = response_db(r, 20 * pow(1000, t));
        cairo_line_to(cr, left + t * (right - left), mid - pixels * db);
    }
    gtk_widget_get_color(area, &ink);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (r->preamp) {
        cairo_path_t *path = cairo_copy_path(cr);
        ink.alpha = 0.74;
        gdk_cairo_set_source_rgba(cr, &ink);
        cairo_set_line_width(cr, 1.5);
        cairo_set_dash(cr, (double[]){ 4, 3 }, 2, 0);
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0);
        cairo_translate(cr, 0, -pixels * r->preamp);
        cairo_append_path(cr, path);
        cairo_path_destroy(path);
    }
    ink.alpha = r->count || r->preamp ? 1 : 0.45;
    gdk_cairo_set_source_rgba(cr, &ink);
    cairo_set_line_width(cr, 2.25);
    cairo_stroke(cr);
}
