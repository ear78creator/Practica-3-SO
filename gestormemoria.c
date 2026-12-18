/*
 * Practica 3 - Sistemas Operativos (2026/2027)
 * Sistema operativo objetivo: Linux (POSIX, GCC, ISO C11)
 * Programa: gestormemoria-v2.c (ejecutable: gestormemoria)
 * Descripcion: Simulador de gestion de memoria con particiones dinamicas.
 *              Ofrece menu interactivo con Peor hueco (Worst Fit) y
 *              Mejor hueco (Best Fit), genera "particiones.txt", muestra
 *              mapa grafico ASCII en consola y exporta informe HTML/SVG.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <limits.h>
#include <signal.h>

#define MEMORIA_TOTAL     2000
#define UNIDAD_MINIMA     100
#define MAX_PROCESOS      100
#define MAX_NOMBRE        32
#define MAX_RUTA          256
#define MAX_INSTANTANEAS  256
#define MAX_BLOQUES       40
#define MAX_DETALLE       256
#define MAX_LINEA_BUFFER  256
#define MAX_TICKS         100000
#define ANCHO_BARRA       80   /* 2000 / 25 = 80 caracteres exactos */

typedef enum {
    ALG_PEOR_HUECO = 1,
    ALG_MEJOR_HUECO = 2
} Algoritmo;

typedef enum {
    PROC_NUEVO = 0,
    PROC_ESPERA = 1,
    PROC_EJECUTANDO = 2,
    PROC_FINALIZADO = 3
} EstadoProceso;

typedef struct {
    char nombre[MAX_NOMBRE];
    int llegada;
    int mem_solicitada;
    int mem_asignada;
    int duracion;
    int orden_entrada;
    EstadoProceso estado;
    int instante_carga;
    int instante_fin;
    int direccion_inicio;
    int tiempo_espera;
} Proceso;

typedef struct Particion {
    int inicio;
    int tamano;
    char estado[MAX_NOMBRE];
    bool ocupada;
    struct Particion *anterior;
    struct Particion *siguiente;
} Particion;

typedef struct {
    int inicio;
    int tamano;
    char estado[MAX_NOMBRE];
    bool ocupada;
} BloqueSnapshot;

typedef struct {
    int tiempo;
    char detalle[MAX_DETALLE];
    int num_bloques;
    BloqueSnapshot bloques[MAX_BLOQUES];
    int mem_ocupada;
    int num_huecos;
    int mayor_hueco;
    int procesos_esperando;
} Instantanea;

typedef struct {
    Algoritmo algoritmo;
    int tiempo_total;
    int num_procesos;
    int num_instantaneas;
    int max_huecos;
    int eventos_espera;
    int frag_interna_total;
    double uso_medio_pct;
    double espera_media;
    double frag_externa_media;
    int instantanea_frag_ext;
    Instantanea historial[MAX_INSTANTANEAS];
    Proceso procesos_finales[MAX_PROCESOS];
} ResultadoSimulacion;

typedef struct {
    double suma_uso;
    int ticks_contados;
    double suma_frag_ext;
    int cnt_frag_ext;
    int llegada_min;
} AcumuladorMetricas;

static volatile sig_atomic_t g_interrumpido = 0;

/* -------------------------------------------------------------------------- */
/*                      SENALES POSIX (LINUX)                                 */
/* -------------------------------------------------------------------------- */

static void manejar_senal(int senal) {
    (void)senal;
    g_interrumpido = 1;
}

static bool instalar_manejador_senales(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = manejar_senal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, NULL) != 0) {
        perror("sigaction SIGINT");
        return false;
    }
    if (sigaction(SIGTERM, &sa, NULL) != 0) {
        perror("sigaction SIGTERM");
        return false;
    }
    return true;
}

/* -------------------------------------------------------------------------- */
/*                      FUNCIONES DE UTILIDAD Y ENTRADA                       */
/* -------------------------------------------------------------------------- */

static const char *nombre_algoritmo(Algoritmo alg) {
    if (alg == ALG_PEOR_HUECO) {
        return "Peor hueco (Worst Fit)";
    }
    return "Mejor hueco (Best Fit)";
}

static int redondear_memoria(int memoria) {
    return ((memoria + UNIDAD_MINIMA - 1) / UNIDAD_MINIMA) * UNIDAD_MINIMA;
}

static char *saltar_espacios(char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') {
        p++;
    }
    return p;
}

static bool es_linea_ignorable(const char *p) {
    return (*p == '\0' || *p == '\n' || *p == '#');
}

static bool parsear_linea_proceso(const char *texto, int num_linea,
                                  const char *ruta, int orden,
                                  Proceso *destino) {
    Proceso proc;
    memset(&proc, 0, sizeof(proc));

    if (sscanf(texto, "%31s %d %d %d", proc.nombre, &proc.llegada,
               &proc.mem_solicitada, &proc.duracion) != 4) {
        fprintf(stderr, "Error de formato en linea %d de '%s'.\n", num_linea, ruta);
        return false;
    }
    if (proc.llegada < 0 || proc.mem_solicitada <= 0 || proc.duracion <= 0) {
        fprintf(stderr, "Error: valores invalidos en linea %d (%s).\n",
                num_linea, proc.nombre);
        return false;
    }

    proc.mem_asignada = redondear_memoria(proc.mem_solicitada);
    if (proc.mem_asignada > MEMORIA_TOTAL) {
        fprintf(stderr, "Error: el proceso %s requiere %d (> %d).\n",
                proc.nombre, proc.mem_asignada, MEMORIA_TOTAL);
        return false;
    }

    proc.orden_entrada = orden;
    proc.estado = PROC_NUEVO;
    proc.instante_carga = -1;
    proc.instante_fin = -1;
    proc.direccion_inicio = -1;
    proc.tiempo_espera = 0;
    *destino = proc;
    return true;
}

static int cargar_procesos(const char *ruta, Proceso lista[], int max_procesos) {
    FILE *fp = fopen(ruta, "r");
    char linea[MAX_LINEA_BUFFER];
    int count = 0;
    int num_linea = 0;
    bool error = false;
    bool limite_alcanzado = false;

    if (fp == NULL) {
        fprintf(stderr, "Error: no se pudo abrir el fichero '%s'.\n", ruta);
        return -1;
    }
    while (!error && !limite_alcanzado && fgets(linea, sizeof(linea), fp) != NULL) {
        char *p = saltar_espacios(linea);
        num_linea++;
        if (!es_linea_ignorable(p)) {
            if (count >= max_procesos) {
                fprintf(stderr, "Aviso: limite de %d procesos alcanzado.\n", max_procesos);
                limite_alcanzado = true;
            } else if (!parsear_linea_proceso(p, num_linea, ruta, count, &lista[count])) {
                error = true;
            } else {
                count++;
            }
        }
    }
    fclose(fp);
    if (error || count == 0) {
        if (!error) {
            fprintf(stderr, "Error: el fichero '%s' no contiene procesos validos.\n", ruta);
        }
        return -1;
    }
    return count;
}

static int comparar_procesos(const void *a, const void *b) {
    const Proceso *p1 = (const Proceso *)a;
    const Proceso *p2 = (const Proceso *)b;
    if (p1->llegada != p2->llegada) {
        return p1->llegada - p2->llegada;
    }
    return p1->orden_entrada - p2->orden_entrada;
}

static void ordenar_procesos(Proceso lista[], int n) {
    qsort(lista, (size_t)n, sizeof(Proceso), comparar_procesos);
}

static void reiniciar_procesos(const Proceso origen[], Proceso destino[], int n) {
    for (int i = 0; i < n; i++) {
        destino[i] = origen[i];
        destino[i].estado = PROC_NUEVO;
        destino[i].instante_carga = -1;
        destino[i].instante_fin = -1;
        destino[i].direccion_inicio = -1;
        destino[i].tiempo_espera = 0;
    }
}

static void anexar_detalle(char *detalle, size_t max_len, const char *texto) {
    size_t actual = strlen(detalle);
    if (actual > 0 && actual + 2 < max_len) {
        strcat(detalle, ", ");
        actual += 2;
    }
    if (actual + 1 < max_len) {
        strncat(detalle, texto, max_len - actual - 1);
    }
}

/* -------------------------------------------------------------------------- */
/*              GESTION DE LA LISTA DOBLEMENTE ENLAZADA                       */
/* -------------------------------------------------------------------------- */

static Particion *inicializar_memoria(void) {
    Particion *inicial = (Particion *)malloc(sizeof(Particion));
    if (inicial == NULL) {
        fprintf(stderr, "Error: memoria dinamica insuficiente.\n");
        return NULL;
    }
    inicial->inicio = 0;
    inicial->tamano = MEMORIA_TOTAL;
    strcpy(inicial->estado, "hueco");
    inicial->ocupada = false;
    inicial->anterior = NULL;
    inicial->siguiente = NULL;
    return inicial;
}

static void liberar_memoria(Particion **cabeza) {
    if (cabeza != NULL) {
        Particion *actual = *cabeza;
        while (actual != NULL) {
            Particion *sig = actual->siguiente;
            free(actual);
            actual = sig;
        }
        *cabeza = NULL;
    }
}

static void fusionar_con_vecinos(Particion *hueco) {
    if (hueco == NULL || hueco->ocupada) {
        return;
    }
    if (hueco->siguiente != NULL && !hueco->siguiente->ocupada) {
        Particion *der = hueco->siguiente;
        hueco->tamano += der->tamano;
        hueco->siguiente = der->siguiente;
        if (der->siguiente != NULL) {
            der->siguiente->anterior = hueco;
        }
        free(der);
    }
    if (hueco->anterior != NULL && !hueco->anterior->ocupada) {
        Particion *izq = hueco->anterior;
        izq->tamano += hueco->tamano;
        izq->siguiente = hueco->siguiente;
        if (hueco->siguiente != NULL) {
            hueco->siguiente->anterior = izq;
        }
        free(hueco);
    }
}

static bool liberar_particion_en_dir(Particion *cabeza, int dir_inicio) {
    Particion *p = cabeza;
    bool encontrada = false;

    while (p != NULL && !encontrada) {
        if (p->ocupada && p->inicio == dir_inicio) {
            p->ocupada = false;
            strcpy(p->estado, "hueco");
            fusionar_con_vecinos(p);
            encontrada = true;
        } else {
            p = p->siguiente;
        }
    }
    return encontrada;
}

static int liberar_procesos_finalizados(Particion *cabeza, Proceso procesos[],
                                        int n, int t, char *detalle,
                                        size_t max_det) {
    int liberados = 0;

    for (int i = 0; i < n; i++) {
        if (procesos[i].estado == PROC_EJECUTANDO &&
            procesos[i].instante_fin == t) {
            char msg[64];
            liberar_particion_en_dir(cabeza, procesos[i].direccion_inicio);
            procesos[i].estado = PROC_FINALIZADO;
            liberados++;
            snprintf(msg, sizeof(msg), "Sale %s", procesos[i].nombre);
            anexar_detalle(detalle, max_det, msg);
        }
    }
    return liberados;
}

static bool dividir_hueco(Particion *hueco, int tam_asignado) {
    int sobrante = hueco->tamano - tam_asignado;
    if (sobrante <= 0) {
        return true;
    }

    Particion *nuevo_hueco = (Particion *)malloc(sizeof(Particion));
    if (nuevo_hueco == NULL) {
        fprintf(stderr, "Error: memoria insuficiente al dividir particion.\n");
        return false;
    }
    nuevo_hueco->inicio = hueco->inicio + tam_asignado;
    nuevo_hueco->tamano = sobrante;
    strcpy(nuevo_hueco->estado, "hueco");
    nuevo_hueco->ocupada = false;
    nuevo_hueco->anterior = hueco;
    nuevo_hueco->siguiente = hueco->siguiente;
    if (hueco->siguiente != NULL) {
        hueco->siguiente->anterior = nuevo_hueco;
    }
    hueco->siguiente = nuevo_hueco;
    hueco->tamano = tam_asignado;
    return true;
}

static bool asignar_en_particion(Particion *hueco, Proceso *proc, int t) {
    if (hueco == NULL || hueco->ocupada || hueco->tamano < proc->mem_asignada) {
        return false;
    }
    if (!dividir_hueco(hueco, proc->mem_asignada)) {
        return false;
    }

    hueco->ocupada = true;
    strncpy(hueco->estado, proc->nombre, MAX_NOMBRE - 1);
    hueco->estado[MAX_NOMBRE - 1] = '\0';
    proc->estado = PROC_EJECUTANDO;
    proc->direccion_inicio = hueco->inicio;
    proc->instante_carga = t;
    proc->instante_fin = t + proc->duracion;
    proc->tiempo_espera = t - proc->llegada;
    return true;
}

/* -------------------------------------------------------------------------- */
/*                       ALGORITMOS DE ASIGNACION                             */
/* -------------------------------------------------------------------------- */

static Particion *buscar_mejor_hueco(Particion *cabeza, int tam_requerido) {
    Particion *mejor = NULL;
    int menor_tam = INT_MAX;

    for (Particion *p = cabeza; p != NULL; p = p->siguiente) {
        if (!p->ocupada && p->tamano >= tam_requerido && p->tamano < menor_tam) {
            menor_tam = p->tamano;
            mejor = p;
        }
    }
    return mejor;
}

static Particion *buscar_peor_hueco(Particion *cabeza, int tam_requerido) {
    Particion *peor = NULL;
    int mayor_tam = -1;

    for (Particion *p = cabeza; p != NULL; p = p->siguiente) {
        if (!p->ocupada && p->tamano >= tam_requerido && p->tamano > mayor_tam) {
            mayor_tam = p->tamano;
            peor = p;
        }
    }
    return peor;
}

static Particion *seleccionar_hueco(Algoritmo alg, Particion *cabeza, int tam) {
    if (alg == ALG_PEOR_HUECO) {
        return buscar_peor_hueco(cabeza, tam);
    }
    return buscar_mejor_hueco(cabeza, tam);
}

/* -------------------------------------------------------------------------- */
/*                    SALIDA Y VISUALIZACION GRAFICA                          */
/* -------------------------------------------------------------------------- */

static void escribir_estado_fichero(FILE *fp, int t, Particion *cabeza) {
    fprintf(fp, "%d", t);
    for (Particion *p = cabeza; p != NULL; p = p->siguiente) {
        fprintf(fp, " [%d %s %d]", p->inicio, p->estado, p->tamano);
    }
    fprintf(fp, "\n");
}

static void capturar_instantanea(Instantanea *snap, int t, const char *detalle,
                                 Particion *cabeza, int esperando) {
    int idx = 0;
    memset(snap, 0, sizeof(*snap));
    snap->tiempo = t;
    strncpy(snap->detalle, detalle, MAX_DETALLE - 1);
    snap->procesos_esperando = esperando;

    for (Particion *p = cabeza; p != NULL && idx < MAX_BLOQUES; p = p->siguiente) {
        snap->bloques[idx].inicio = p->inicio;
        snap->bloques[idx].tamano = p->tamano;
        strncpy(snap->bloques[idx].estado, p->estado, MAX_NOMBRE - 1);
        snap->bloques[idx].ocupada = p->ocupada;
        if (p->ocupada) {
            snap->mem_ocupada += p->tamano;
        } else {
            snap->num_huecos++;
            if (p->tamano > snap->mayor_hueco) {
                snap->mayor_hueco = p->tamano;
            }
        }
        idx++;
    }
    snap->num_bloques = idx;
}

static void formatear_segmento_barra(const BloqueSnapshot *b, char *buf) {
    int ancho = b->tamano / (MEMORIA_TOTAL / ANCHO_BARRA);
    if (ancho < 2) {
        ancho = 2;
    }
    memset(buf, b->ocupada ? '#' : '.', (size_t)ancho);
    buf[0] = '|';
    buf[ancho] = '\0';

    size_t len_etiq = strlen(b->estado);
    if (b->ocupada && ancho >= (int)len_etiq + 2) {
        int pos = 1 + (ancho - 1 - (int)len_etiq) / 2;
        memcpy(buf + pos, b->estado, len_etiq);
    } else if (!b->ocupada && ancho >= 4) {
        const char *h = (ancho >= 8) ? "hueco" : "h";
        size_t lh = strlen(h);
        int pos = 1 + (ancho - 1 - (int)lh) / 2;
        memcpy(buf + pos, h, lh);
    }
}

static void imprimir_estado_consola(const Instantanea *snap) {
    int suma = 0;
    printf("\nInstante %2d | %s\n", snap->tiempo, snap->detalle);
    printf("  Texto : %d", snap->tiempo);
    for (int i = 0; i < snap->num_bloques; i++) {
        const BloqueSnapshot *b = &snap->bloques[i];
        printf(" [%d %s %d]", b->inicio, b->estado, b->tamano);
        suma += b->tamano;
    }
    printf("  (Total=%d, Uso=%.1f%%)\n", suma,
           100.0 * (double)snap->mem_ocupada / (double)MEMORIA_TOTAL);

    printf("  Mapa  : ");
    for (int i = 0; i < snap->num_bloques; i++) {
        char buf[ANCHO_BARRA + 4];
        formatear_segmento_barra(&snap->bloques[i], buf);
        printf("%s", buf);
    }
    printf("|\n");
    printf("  Dir.  : 0                   500                 1000                1500               2000\n");
}

static const char *obtener_tono_gris_proceso(const char *nombre) {
    static const char *tonos[] = {"#262626", "#404040", "#595959", "#6E6E6E"};
    unsigned int hash = 0;
    for (int i = 0; nombre[i] != '\0'; i++) {
        hash = hash * 31u + (unsigned char)nombre[i];
    }
    return tonos[hash % (sizeof(tonos) / sizeof(tonos[0]))];
}

static void escribir_kpis_html(FILE *fp, const ResultadoSimulacion *res) {
    fprintf(fp, "<div class='kpis'>\n");
    fprintf(fp, "  <div class='kpi'><span>Tiempo total</span><strong>%d u.t.</strong></div>\n", res->tiempo_total);
    fprintf(fp, "  <div class='kpi'><span>Uso medio</span><strong>%.1f%%</strong></div>\n", res->uso_medio_pct);
    fprintf(fp, "  <div class='kpi'><span>Espera media</span><strong>%.2f u.t.</strong></div>\n", res->espera_media);
    fprintf(fp, "  <div class='kpi'><span>Max. huecos</span><strong>%d</strong></div>\n", res->max_huecos);
    fprintf(fp, "  <div class='kpi'><span>Frag. interna total</span><strong>%d</strong></div>\n", res->frag_interna_total);
    fprintf(fp, "</div>\n");
}

static void escribir_fila_svg(FILE *fp, const Instantanea *s, int y) {
    const int margen_izq = 60;
    const int ancho_barra = 860;
    const int alto_barra = 30;

    fprintf(fp, "<text x='8' y='%d' font-size='12' font-weight='bold' fill='#111111'>t=%d</text>\n",
            y + 19, s->tiempo);
    for (int j = 0; j < s->num_bloques; j++) {
        const BloqueSnapshot *b = &s->bloques[j];
        int x = margen_izq + (b->inicio * ancho_barra) / MEMORIA_TOTAL;
        int w = (b->tamano * ancho_barra) / MEMORIA_TOTAL;
        const char *fill = b->ocupada ? obtener_tono_gris_proceso(b->estado) : "#F0F0F0";
        const char *txt = b->ocupada ? "#FFFFFF" : "#222222";
        const char *borde = b->ocupada ? "#FFFFFF" : "#888888";

        fprintf(fp, "<g><title>t=%d | [%d %s %d]</title>",
                s->tiempo, b->inicio, b->estado, b->tamano);
        fprintf(fp, "<rect x='%d' y='%d' width='%d' height='%d' rx='2' fill='%s' stroke='%s' stroke-width='1'%s/>",
                x, y, w, alto_barra, fill, borde, b->ocupada ? "" : " stroke-dasharray='4,2'");
        if (w >= 48) {
            fprintf(fp, "<text x='%d' y='%d' font-size='11' font-weight='bold' fill='%s' text-anchor='middle'>%s (%d)</text>",
                    x + w / 2, y + 19, txt, b->estado, b->tamano);
        } else if (w >= 26) {
            fprintf(fp, "<text x='%d' y='%d' font-size='10' font-weight='bold' fill='%s' text-anchor='middle'>%s</text>",
                    x + w / 2, y + 19, txt, b->ocupada ? b->estado : "h");
        }
        fprintf(fp, "</g>\n");
    }
    fprintf(fp, "<text x='%d' y='%d' font-size='10' fill='#555555'>%s</text>\n",
            margen_izq, y + alto_barra + 11, s->detalle);
}

static void escribir_svg_html(FILE *fp, const ResultadoSimulacion *res) {
    const int svg_w = 960;
    const int margen_izq = 60;
    const int ancho_barra = 860;
    const int alto_fila = 46;
    const int margen_sup = 38;
    const int svg_h = margen_sup + res->num_instantaneas * alto_fila + 40;

    fprintf(fp, "<svg viewBox='0 0 %d %d' width='100%%' xmlns='http://www.w3.org/2000/svg'>\n",
            svg_w, svg_h);
    for (int d = 0; d <= MEMORIA_TOTAL; d += 500) {
        int x = margen_izq + (d * ancho_barra) / MEMORIA_TOTAL;
        fprintf(fp, "<line x1='%d' y1='%d' x2='%d' y2='%d' stroke='#CCCCCC' stroke-dasharray='3,3'/>\n",
                x, margen_sup - 8, x, svg_h - 24);
        fprintf(fp, "<text x='%d' y='%d' font-size='11' fill='#333333' text-anchor='middle'>%d</text>\n",
                x, margen_sup - 14, d);
    }
    for (int i = 0; i < res->num_instantaneas; i++) {
        escribir_fila_svg(fp, &res->historial[i], margen_sup + i * alto_fila);
    }
    fprintf(fp, "</svg>\n");
}

static void escribir_tabla_html(FILE *fp, const ResultadoSimulacion *res) {
    fprintf(fp, "<table><thead><tr><th>Proceso</th><th>Llegada</th><th>Sol.</th><th>Asig.</th>"
                "<th>Frag. Int.</th><th>Carga</th><th>Fin</th><th>Espera</th><th>Dir. Inicio</th></tr></thead><tbody>\n");
    for (int i = 0; i < res->num_procesos; i++) {
        const Proceso *p = &res->procesos_finales[i];
        fprintf(fp, "<tr><td>%s</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td><td>%d</td></tr>\n",
                p->nombre, p->llegada, p->mem_solicitada, p->mem_asignada,
                p->mem_asignada - p->mem_solicitada, p->instante_carga,
                p->instante_fin, p->tiempo_espera, p->direccion_inicio);
    }
    fprintf(fp, "</tbody></table>\n");
}

static void escribir_bloque_html_simulacion(FILE *fp, const ResultadoSimulacion *res) {
    fprintf(fp, "<section class='panel'>\n<h2>%s</h2>\n", nombre_algoritmo(res->algoritmo));
    escribir_kpis_html(fp, res);
    escribir_svg_html(fp, res);
    escribir_tabla_html(fp, res);
    fprintf(fp, "</section>\n");
}

static bool exportar_html(const char *ruta_html, const ResultadoSimulacion *r1,
                          const ResultadoSimulacion *r2) {
    FILE *fp = fopen(ruta_html, "w");
    if (fp == NULL) {
        fprintf(stderr, "Error: no se pudo generar '%s'.\n", ruta_html);
        return false;
    }

    fprintf(fp, "<!DOCTYPE html><html lang='es'><head><meta charset='UTF-8'>\n"
                "<title>Practica 3 - Mapa de Memoria</title>\n"
                "<style>body{font-family:Liberation Sans,Arial,sans-serif;background:#FFFFFF;color:#111111;margin:24px;}"
                "h1{color:#000000;border-bottom:2px solid #000000;padding-bottom:6px;margin-bottom:4px;}"
                "h2{color:#111111;margin-top:0;border-bottom:1px solid #BFBFBF;padding-bottom:4px;}"
                ".sub{color:#444444;margin-top:6px;font-size:13px;}"
                ".panel{background:#FFFFFF;border:1px solid #BFBFBF;padding:16px 20px;margin:18px 0;}"
                ".kpis{display:flex;gap:10px;flex-wrap:wrap;margin:10px 0 14px;}"
                ".kpi{background:#F5F5F5;border:1px solid #CCCCCC;padding:6px 12px;min-width:115px;}"
                ".kpi span{display:block;font-size:11px;color:#555555;} .kpi strong{font-size:16px;color:#000000;}"
                "table{width:100%%;border-collapse:collapse;margin-top:12px;font-size:13px;}"
                "th,td{border:1px solid #BFBFBF;padding:5px 8px;text-align:center;}"
                "th{background:#EAEAEA;color:#000000;} tr:nth-child(even){background:#FAFAFA;}</style></head><body>\n");
    fprintf(fp, "<h1>Simulacion de Gestion de Memoria - Particiones Dinamicas</h1>\n"
                "<p class='sub'>Linux (POSIX / ISO C11) | Memoria total: %d | Unidad minima: %d</p>\n",
                MEMORIA_TOTAL, UNIDAD_MINIMA);
    if (r1 != NULL) {
        escribir_bloque_html_simulacion(fp, r1);
    }
    if (r2 != NULL) {
        escribir_bloque_html_simulacion(fp, r2);
    }
    fprintf(fp, "</body></html>\n");
    fclose(fp);
    return true;
}

static void imprimir_resumen_procesos(const ResultadoSimulacion *res) {
    printf("\nResumen de procesos (%s):\n", nombre_algoritmo(res->algoritmo));
    printf("  %-6s %7s %6s %6s %6s %6s %6s %6s %7s\n",
           "Proc", "Llegada", "Sol.", "Asig.", "F.Int", "Carga", "Fin", "Espera", "Inicio");
    printf("  ----------------------------------------------------------------\n");
    for (int i = 0; i < res->num_procesos; i++) {
        const Proceso *p = &res->procesos_finales[i];
        printf("  %-6s %7d %6d %6d %6d %6d %6d %6d %7d\n",
               p->nombre, p->llegada, p->mem_solicitada, p->mem_asignada,
               p->mem_asignada - p->mem_solicitada, p->instante_carga,
               p->instante_fin, p->tiempo_espera, p->direccion_inicio);
    }
    printf("  Tiempo total: %d | Uso medio: %.1f%% | Espera media: %.2f | Max huecos: %d\n",
           res->tiempo_total, res->uso_medio_pct, res->espera_media, res->max_huecos);
}

/* -------------------------------------------------------------------------- */
/*                       MOTOR DE SIMULACION                                  */
/* -------------------------------------------------------------------------- */

static bool todos_finalizados(const Proceso procesos[], int n) {
    for (int i = 0; i < n; i++) {
        if (procesos[i].estado != PROC_FINALIZADO) {
            return false;
        }
    }
    return true;
}

static void admitir_procesos_llegados(Proceso procesos[], int n, int t) {
    for (int i = 0; i < n; i++) {
        if (procesos[i].estado == PROC_NUEVO && procesos[i].llegada <= t) {
            procesos[i].estado = PROC_ESPERA;
        }
    }
}

static int intentar_asignar_en_espera(Algoritmo alg, Particion *cabeza,
                                      Proceso procesos[], int n, int t,
                                      char *detalle, size_t max_det,
                                      int *esperando) {
    int asignados = 0;
    *esperando = 0;

    for (int i = 0; i < n; i++) {
        if (procesos[i].estado == PROC_ESPERA) {
            Particion *hueco = seleccionar_hueco(alg, cabeza, procesos[i].mem_asignada);
            if (hueco != NULL && asignar_en_particion(hueco, &procesos[i], t)) {
                char msg[64];
                snprintf(msg, sizeof(msg), "Entra %s", procesos[i].nombre);
                anexar_detalle(detalle, max_det, msg);
                asignados++;
            } else {
                (*esperando)++;
            }
        }
    }
    return asignados;
}

static void registrar_estado_tick(FILE *fp_out, int t, const char *detalle,
                                  Particion *cabeza, int esperando,
                                  ResultadoSimulacion *res,
                                  AcumuladorMetricas *acc) {
    char texto[MAX_DETALLE];
    strncpy(texto, detalle, MAX_DETALLE - 1);
    texto[MAX_DETALLE - 1] = '\0';

    if (esperando > 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "(%d en espera)", esperando);
        anexar_detalle(texto, sizeof(texto), msg);
        res->eventos_espera++;
    }

    escribir_estado_fichero(fp_out, t, cabeza);
    if (res->num_instantaneas < MAX_INSTANTANEAS) {
        Instantanea *snap = &res->historial[res->num_instantaneas++];
        capturar_instantanea(snap, t, texto, cabeza, esperando);
        imprimir_estado_consola(snap);
        if (snap->num_huecos > res->max_huecos) {
            res->max_huecos = snap->num_huecos;
        }
        if ((MEMORIA_TOTAL - snap->mem_ocupada) > 0 && esperando > 0) {
            acc->suma_frag_ext += (double)((MEMORIA_TOTAL - snap->mem_ocupada) - snap->mayor_hueco);
            acc->cnt_frag_ext++;
            res->instantanea_frag_ext++;
        }
    }
    res->tiempo_total = t;
}

static void acumular_uso_tick(Particion *cabeza, int t,
                              AcumuladorMetricas *acc) {
    int ocupada = 0;
    if (t < acc->llegada_min) {
        return;
    }
    for (Particion *p = cabeza; p != NULL; p = p->siguiente) {
        if (p->ocupada) {
            ocupada += p->tamano;
        }
    }
    acc->suma_uso += 100.0 * (double)ocupada / (double)MEMORIA_TOTAL;
    acc->ticks_contados++;
}

static void procesar_instante(Algoritmo alg, FILE *fp_out, Particion *cabeza,
                              Proceso procesos[], int n, int t,
                              ResultadoSimulacion *res,
                              AcumuladorMetricas *acc) {
    char detalle[MAX_DETALLE] = "";
    int esperando = 0;
    int eventos = liberar_procesos_finalizados(cabeza, procesos, n, t,
                                               detalle, sizeof(detalle));
    admitir_procesos_llegados(procesos, n, t);
    eventos += intentar_asignar_en_espera(alg, cabeza, procesos, n, t,
                                          detalle, sizeof(detalle), &esperando);
    if (eventos > 0) {
        registrar_estado_tick(fp_out, t, detalle, cabeza, esperando, res, acc);
    }
    if (!todos_finalizados(procesos, n)) {
        acumular_uso_tick(cabeza, t, acc);
    }
}

static void calcular_metricas_simulacion(const Proceso procesos[], int n,
                                         const AcumuladorMetricas *acc,
                                         ResultadoSimulacion *res) {
    int suma_espera = 0;
    int frag_interna = 0;

    for (int i = 0; i < n; i++) {
        res->procesos_finales[i] = procesos[i];
        suma_espera += procesos[i].tiempo_espera;
        frag_interna += (procesos[i].mem_asignada - procesos[i].mem_solicitada);
    }
    res->frag_interna_total = frag_interna;
    res->espera_media = (double)suma_espera / (double)n;
    if (acc->ticks_contados > 0) {
        res->uso_medio_pct = acc->suma_uso / (double)acc->ticks_contados;
    }
    if (acc->cnt_frag_ext > 0) {
        res->frag_externa_media = acc->suma_frag_ext / (double)acc->cnt_frag_ext;
    }
}

static void imprimir_cabecera_simulacion(Algoritmo alg, const char *ruta_salida) {
    printf("\n====================================================================\n");
    printf("  SIMULACION: %s\n", nombre_algoritmo(alg));
    printf("  Salida: %s | Memoria total: %d | Unidad minima: %d\n",
           ruta_salida, MEMORIA_TOTAL, UNIDAD_MINIMA);
    printf("====================================================================\n");
}

static bool ejecutar_simulacion(Algoritmo alg, const Proceso base[], int n,
                                const char *ruta_salida,
                                ResultadoSimulacion *res) {
    Proceso procesos[MAX_PROCESOS];
    AcumuladorMetricas acc;
    Particion *cabeza = NULL;
    FILE *fp_out = NULL;
    bool exito = false;
    int t = 0;

    memset(res, 0, sizeof(*res));
    memset(&acc, 0, sizeof(acc));
    res->algoritmo = alg;
    res->num_procesos = n;
    acc.llegada_min = base[0].llegada;

    reiniciar_procesos(base, procesos, n);
    cabeza = inicializar_memoria();
    if (cabeza != NULL) {
        fp_out = fopen(ruta_salida, "w");
        if (fp_out == NULL) {
            fprintf(stderr, "Error: no se pudo crear '%s'.\n", ruta_salida);
        } else {
            imprimir_cabecera_simulacion(alg, ruta_salida);
            while (!todos_finalizados(procesos, n) && !g_interrumpido && t <= MAX_TICKS) {
                procesar_instante(alg, fp_out, cabeza, procesos, n, t, res, &acc);
                t++;
            }
            exito = (!g_interrumpido && t <= MAX_TICKS);
            if (t > MAX_TICKS) {
                fprintf(stderr, "Error: limite de ticks superado.\n");
            }
        }
    }
    if (fp_out != NULL) {
        fclose(fp_out);
    }
    liberar_memoria(&cabeza);
    if (exito) {
        calcular_metricas_simulacion(procesos, n, &acc, res);
        imprimir_resumen_procesos(res);
    }
    return exito;
}

/* -------------------------------------------------------------------------- */
/*                       MENU Y FUNCION PRINCIPAL                             */
/* -------------------------------------------------------------------------- */

static int leer_opcion_menu(void) {
    char linea[MAX_LINEA_BUFFER];
    int opcion = -1;

    if (fgets(linea, sizeof(linea), stdin) == NULL) {
        return 0;
    }
    if (sscanf(linea, "%d", &opcion) != 1) {
        return -1;
    }
    return opcion;
}

static int mostrar_menu(const char *ruta_entrada) {
    printf("\n+--------------------------------------------------------------+\n");
    printf("|    GESTOR DE MEMORIA - PARTICIONES DINAMICAS (2000 / 100)    |\n");
    printf("+--------------------------------------------------------------+\n");
    printf("| Fichero activo: %-44s |\n", ruta_entrada);
    printf("|  1. Simular algoritmo Peor Hueco (Worst Fit)                 |\n");
    printf("|  2. Simular algoritmo Mejor Hueco (Best Fit)                 |\n");
    printf("|  3. Ejecutar y comparar ambos algoritmos                     |\n");
    printf("|  4. Cambiar fichero de entrada                               |\n");
    printf("|  0. Salir                                                    |\n");
    printf("+--------------------------------------------------------------+\n");
    printf("Seleccione una opcion: ");
    fflush(stdout);
    return leer_opcion_menu();
}

static void ejecutar_y_exportar_uno(Algoritmo alg, const Proceso base[], int n,
                                    ResultadoSimulacion *res) {
    if (ejecutar_simulacion(alg, base, n, "particiones.txt", res)) {
        if (exportar_html("grafico_memoria.html", res, NULL)) {
            printf("Archivos generados: 'particiones.txt' y 'grafico_memoria.html'.\n");
        }
    }
}

static void ejecutar_y_comparar(const Proceso base[], int n,
                                ResultadoSimulacion *r1,
                                ResultadoSimulacion *r2) {
    if (ejecutar_simulacion(ALG_PEOR_HUECO, base, n, "particiones_peor_hueco.txt", r1) &&
        ejecutar_simulacion(ALG_MEJOR_HUECO, base, n, "particiones_mejor_hueco.txt", r2)) {
        if (exportar_html("grafico_comparativo.html", r1, r2)) {
            printf("\nArchivos generados: 'particiones_peor_hueco.txt', "
                   "'particiones_mejor_hueco.txt' y 'grafico_comparativo.html'.\n");
        }
    }
}

static void cambiar_fichero_entrada(char *ruta_entrada, Proceso base[],
                                    int *num_procesos) {
    char nueva_ruta[MAX_RUTA];
    printf("Nueva ruta del fichero de procesos: ");
    fflush(stdout);
    if (fgets(nueva_ruta, sizeof(nueva_ruta), stdin) != NULL) {
        Proceso temp[MAX_PROCESOS];
        int n_temp;
        nueva_ruta[strcspn(nueva_ruta, "\r\n")] = '\0';
        n_temp = cargar_procesos(nueva_ruta, temp, MAX_PROCESOS);
        if (n_temp > 0) {
            strncpy(ruta_entrada, nueva_ruta, MAX_RUTA - 1);
            ruta_entrada[MAX_RUTA - 1] = '\0';
            memcpy(base, temp, (size_t)n_temp * sizeof(Proceso));
            *num_procesos = n_temp;
            ordenar_procesos(base, *num_procesos);
            printf("Fichero actualizado (%d procesos).\n", *num_procesos);
        }
    }
}

static void procesar_opcion_menu(int opcion, char *ruta_entrada,
                                 Proceso base[], int *num_procesos,
                                 bool *salir) {
    ResultadoSimulacion res1;
    ResultadoSimulacion res2;

    if (opcion == 1) {
        ejecutar_y_exportar_uno(ALG_PEOR_HUECO, base, *num_procesos, &res1);
    } else if (opcion == 2) {
        ejecutar_y_exportar_uno(ALG_MEJOR_HUECO, base, *num_procesos, &res1);
    } else if (opcion == 3) {
        ejecutar_y_comparar(base, *num_procesos, &res1, &res2);
    } else if (opcion == 4) {
        cambiar_fichero_entrada(ruta_entrada, base, num_procesos);
    } else if (opcion == 0) {
        *salir = true;
        printf("Saliendo de gestormemoria.\n");
    } else {
        printf("Opcion no valida. Intente de nuevo (0-4).\n");
    }
}

static void obtener_ruta_inicial(int argc, char *argv[], char *ruta) {
    strncpy(ruta, "procesos.txt", MAX_RUTA - 1);
    ruta[MAX_RUTA - 1] = '\0';

    if (argc >= 2) {
        strncpy(ruta, argv[1], MAX_RUTA - 1);
        ruta[MAX_RUTA - 1] = '\0';
    } else {
        char buffer[MAX_RUTA];
        printf("Introduzca el fichero de entrada [Enter = procesos.txt]: ");
        fflush(stdout);
        if (fgets(buffer, sizeof(buffer), stdin) != NULL) {
            buffer[strcspn(buffer, "\r\n")] = '\0';
            if (strlen(buffer) > 0) {
                strncpy(ruta, buffer, MAX_RUTA - 1);
                ruta[MAX_RUTA - 1] = '\0';
            }
        }
    }
}

int main(int argc, char *argv[]) {
    char ruta_entrada[MAX_RUTA];
    Proceso procesos_base[MAX_PROCESOS];
    int num_procesos = 0;
    bool salir = false;

    if (!instalar_manejador_senales()) {
        return EXIT_FAILURE;
    }

    obtener_ruta_inicial(argc, argv, ruta_entrada);
    num_procesos = cargar_procesos(ruta_entrada, procesos_base, MAX_PROCESOS);
    if (num_procesos <= 0) {
        return EXIT_FAILURE;
    }
    ordenar_procesos(procesos_base, num_procesos);
    printf("Cargados %d procesos desde '%s'.\n", num_procesos, ruta_entrada);

    while (!salir && !g_interrumpido) {
        int opcion = mostrar_menu(ruta_entrada);
        if (!g_interrumpido) {
            procesar_opcion_menu(opcion, ruta_entrada, procesos_base,
                                 &num_procesos, &salir);
        }
    }

    if (g_interrumpido) {
        fprintf(stderr, "\nPrograma terminado limpiamente por senal POSIX.\n");
    }
    return EXIT_SUCCESS;
}
