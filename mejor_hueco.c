/*
 * Practica 3 - Sistemas Operativos (2026/2027)
 * Sistema operativo objetivo: Linux (POSIX, GCC, ISO C11)
 * Programa: mejor_hueco-v2.c
 * Descripcion: Implementacion independiente del algoritmo Mejor hueco (Best Fit)
 *              para gestion de memoria con particiones dinamicas (2000 / 100).
 *              Genera "particiones.txt" y "grafico_mejor_hueco.html".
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
#define ANCHO_BARRA       80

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
} Instantanea;

static volatile sig_atomic_t g_interrumpido = 0;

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
    return (sigaction(SIGINT, &sa, NULL) == 0 &&
            sigaction(SIGTERM, &sa, NULL) == 0);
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
               &proc.mem_solicitada, &proc.duracion) != 4 ||
        proc.llegada < 0 || proc.mem_solicitada <= 0 || proc.duracion <= 0) {
        fprintf(stderr, "Error en linea %d de '%s'.\n", num_linea, ruta);
        return false;
    }
    proc.mem_asignada = redondear_memoria(proc.mem_solicitada);
    if (proc.mem_asignada > MEMORIA_TOTAL) {
        fprintf(stderr, "Error: %s supera la memoria total (%d).\n",
                proc.nombre, MEMORIA_TOTAL);
        return false;
    }
    proc.orden_entrada = orden;
    proc.estado = PROC_NUEVO;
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
        fprintf(stderr, "Error: no se pudo abrir '%s'.\n", ruta);
        return -1;
    }
    while (!error && !limite_alcanzado && fgets(linea, sizeof(linea), fp) != NULL) {
        char *p = saltar_espacios(linea);
        num_linea++;
        if (!es_linea_ignorable(p)) {
            if (count >= max_procesos) {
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

static Particion *inicializar_memoria(void) {
    Particion *h = (Particion *)malloc(sizeof(Particion));
    if (h == NULL) {
        return NULL;
    }
    h->inicio = 0;
    h->tamano = MEMORIA_TOTAL;
    strcpy(h->estado, "hueco");
    h->ocupada = false;
    h->anterior = NULL;
    h->siguiente = NULL;
    return h;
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
    Particion *nuevo = (Particion *)malloc(sizeof(Particion));
    if (nuevo == NULL) {
        return false;
    }
    nuevo->inicio = hueco->inicio + tam_asignado;
    nuevo->tamano = sobrante;
    strcpy(nuevo->estado, "hueco");
    nuevo->ocupada = false;
    nuevo->anterior = hueco;
    nuevo->siguiente = hueco->siguiente;
    if (hueco->siguiente != NULL) {
        hueco->siguiente->anterior = nuevo;
    }
    hueco->siguiente = nuevo;
    hueco->tamano = tam_asignado;
    return true;
}

static bool asignar_en_particion(Particion *hueco, Proceso *proc, int t) {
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

static bool todos_finalizados(const Proceso procesos[], int n) {
    for (int i = 0; i < n; i++) {
        if (procesos[i].estado != PROC_FINALIZADO) {
            return false;
        }
    }
    return true;
}

static void admitir_llegadas(Proceso procesos[], int n, int t) {
    for (int i = 0; i < n; i++) {
        if (procesos[i].estado == PROC_NUEVO && procesos[i].llegada <= t) {
            procesos[i].estado = PROC_ESPERA;
        }
    }
}

static int asignar_en_espera(Particion *cabeza, Proceso procesos[], int n, int t,
                             char *detalle, size_t max_det, int *esperando) {
    int asignados = 0;
    *esperando = 0;
    for (int i = 0; i < n; i++) {
        if (procesos[i].estado == PROC_ESPERA) {
            Particion *h = buscar_mejor_hueco(cabeza, procesos[i].mem_asignada);
            if (h != NULL && asignar_en_particion(h, &procesos[i], t)) {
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

static void escribir_estado_fichero(FILE *fp, int t, Particion *cabeza) {
    fprintf(fp, "%d", t);
    for (Particion *p = cabeza; p != NULL; p = p->siguiente) {
        fprintf(fp, " [%d %s %d]", p->inicio, p->estado, p->tamano);
    }
    fprintf(fp, "\n");
}

static void capturar_instantanea(Instantanea *s, int t, const char *detalle,
                                 Particion *cabeza) {
    int idx = 0;
    memset(s, 0, sizeof(*s));
    s->tiempo = t;
    strncpy(s->detalle, detalle, MAX_DETALLE - 1);
    for (Particion *p = cabeza; p != NULL && idx < MAX_BLOQUES; p = p->siguiente) {
        s->bloques[idx].inicio = p->inicio;
        s->bloques[idx].tamano = p->tamano;
        strncpy(s->bloques[idx].estado, p->estado, MAX_NOMBRE - 1);
        s->bloques[idx].ocupada = p->ocupada;
        idx++;
    }
    s->num_bloques = idx;
}

static void formatear_segmento_barra(const BloqueSnapshot *b, char *buf) {
    int ancho = b->tamano / (MEMORIA_TOTAL / ANCHO_BARRA);
    if (ancho < 2) {
        ancho = 2;
    }
    memset(buf, b->ocupada ? '#' : '.', (size_t)ancho);
    buf[0] = '|';
    buf[ancho] = '\0';
    size_t len = strlen(b->estado);
    if (b->ocupada && ancho >= (int)len + 2) {
        memcpy(buf + 1 + (ancho - 1 - (int)len) / 2, b->estado, len);
    } else if (!b->ocupada && ancho >= 4) {
        const char *h = (ancho >= 8) ? "hueco" : "h";
        size_t lh = strlen(h);
        memcpy(buf + 1 + (ancho - 1 - (int)lh) / 2, h, lh);
    }
}

static void imprimir_estado_consola(const Instantanea *snap) {
    printf("\nInstante %2d | %s\n", snap->tiempo, snap->detalle);
    printf("  Texto : %d", snap->tiempo);
    for (int i = 0; i < snap->num_bloques; i++) {
        printf(" [%d %s %d]", snap->bloques[i].inicio,
               snap->bloques[i].estado, snap->bloques[i].tamano);
    }
    printf("\n  Mapa  : ");
    for (int i = 0; i < snap->num_bloques; i++) {
        char buf[ANCHO_BARRA + 4];
        formatear_segmento_barra(&snap->bloques[i], buf);
        printf("%s", buf);
    }
    printf("|\n  Dir.  : 0                   500                 1000                1500               2000\n");
}

static void exportar_html_simple(const char *ruta, const Instantanea hist[], int n_hist) {
    FILE *fp = fopen(ruta, "w");
    int svg_h = 38 + n_hist * 44 + 30;
    if (fp == NULL) {
        return;
    }
    fprintf(fp, "<!DOCTYPE html><html lang='es'><head><meta charset='UTF-8'>"
                "<title>Mejor hueco (Best Fit)</title></head><body style='font-family:Liberation Sans,Arial;color:#111111;'>"
                "<h2 style='border-bottom:1px solid #000000;padding-bottom:4px;'>Simulacion: Mejor hueco (Best Fit)</h2>"
                "<svg viewBox='0 0 960 %d' width='100%%' xmlns='http://www.w3.org/2000/svg'>", svg_h);
    for (int i = 0; i < n_hist; i++) {
        int y = 30 + i * 44;
        fprintf(fp, "<text x='8' y='%d' font-size='12' font-weight='bold' fill='#111111'>t=%d</text>", y + 18, hist[i].tiempo);
        for (int j = 0; j < hist[i].num_bloques; j++) {
            const BloqueSnapshot *b = &hist[i].bloques[j];
            int x = 60 + (b->inicio * 860) / MEMORIA_TOTAL;
            int w = (b->tamano * 860) / MEMORIA_TOTAL;
            fprintf(fp, "<rect x='%d' y='%d' width='%d' height='28' rx='2' fill='%s' stroke='%s'/>",
                    x, y, w, b->ocupada ? "#333333" : "#F0F0F0", b->ocupada ? "#FFFFFF" : "#888888");
            if (w >= 46) {
                fprintf(fp, "<text x='%d' y='%d' font-size='10' fill='%s' text-anchor='middle'>%s (%d)</text>",
                        x + w / 2, y + 18, b->ocupada ? "#FFFFFF" : "#222222", b->estado, b->tamano);
            }
        }
    }
    fprintf(fp, "</svg></body></html>\n");
    fclose(fp);
}

static void procesar_instante(FILE *fp_out, Particion *cabeza, Proceso procesos[],
                              int n, int t, Instantanea hist[], int *num_hist) {
    char detalle[MAX_DETALLE] = "";
    int esperando = 0;
    int eventos = liberar_procesos_finalizados(cabeza, procesos, n, t, detalle, sizeof(detalle));
    admitir_llegadas(procesos, n, t);
    eventos += asignar_en_espera(cabeza, procesos, n, t, detalle, sizeof(detalle), &esperando);
    if (eventos > 0) {
        if (esperando > 0) {
            char msg[64];
            snprintf(msg, sizeof(msg), "(%d en espera)", esperando);
            anexar_detalle(detalle, sizeof(detalle), msg);
        }
        escribir_estado_fichero(fp_out, t, cabeza);
        if (*num_hist < MAX_INSTANTANEAS) {
            capturar_instantanea(&hist[*num_hist], t, detalle, cabeza);
            imprimir_estado_consola(&hist[*num_hist]);
            (*num_hist)++;
        }
    }
}

static int ejecutar_algoritmo(const char *ruta_entrada, Proceso procesos[], int n) {
    Particion *cabeza = inicializar_memoria();
    FILE *fp_out = NULL;
    Instantanea historial[MAX_INSTANTANEAS];
    int num_hist = 0;
    int t = 0;
    int rc = EXIT_FAILURE;

    if (cabeza != NULL) {
        fp_out = fopen("particiones.txt", "w");
        if (fp_out != NULL) {
            printf("=== ALGORITMO: Mejor hueco (Best Fit) (Fichero: %s) ===\n", ruta_entrada);
            while (!todos_finalizados(procesos, n) && !g_interrumpido && t <= MAX_TICKS) {
                procesar_instante(fp_out, cabeza, procesos, n, t, historial, &num_hist);
                t++;
            }
            if (!g_interrumpido && t <= MAX_TICKS) {
                exportar_html_simple("grafico_mejor_hueco.html", historial, num_hist);
                printf("\nGenerados 'particiones.txt' y 'grafico_mejor_hueco.html'.\n");
                rc = EXIT_SUCCESS;
            }
        }
    }
    if (fp_out != NULL) {
        fclose(fp_out);
    }
    liberar_memoria(&cabeza);
    return rc;
}

int main(int argc, char *argv[]) {
    char ruta_entrada[MAX_RUTA] = "procesos.txt";
    Proceso procesos[MAX_PROCESOS];
    int n;

    if (!instalar_manejador_senales()) {
        return EXIT_FAILURE;
    }
    if (argc >= 2) {
        strncpy(ruta_entrada, argv[1], MAX_RUTA - 1);
        ruta_entrada[MAX_RUTA - 1] = '\0';
    }
    n = cargar_procesos(ruta_entrada, procesos, MAX_PROCESOS);
    if (n <= 0) {
        return EXIT_FAILURE;
    }
    qsort(procesos, (size_t)n, sizeof(Proceso), comparar_procesos);
    return ejecutar_algoritmo(ruta_entrada, procesos, n);
}
