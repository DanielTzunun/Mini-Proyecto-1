/* sentencias.c - Ejecucion de sentencias y manejo de variables */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <ctype.h>
#include "runtime_interno.h"
#include "utils.h"

static void liberar_variable(VariableRuntime* v) {
    free(v->nombre);
    valor_liberar(&v->valor);
    free(v);
}

static Valor convertir_para_tipo(Tipo tipo, const Valor* valor) {
    if (tipo == TIPO_DECIMAL && valor->clase == VAL_ENTERO)
        return valor_decimal((double)valor->entero);
    return valor_copiar(valor);
}

VariableRuntime* buscar_variable_runtime(const char* nombre) {
    VariableRuntime* encontrado = NULL;
    for (VariableRuntime* v = variables_runtime; v; v = v->siguiente)
        if (strcmp(v->nombre, nombre) == 0 &&
            (!encontrado || v->ambito > encontrado->ambito))
            encontrado = v;
    return encontrado;
}

int declarar_variable_runtime(const char* nombre, Tipo tipo, const Valor* valor) {
    VariableRuntime* v = malloc(sizeof(VariableRuntime));
    v->nombre = copiar_cadena(nombre);
    v->tipo = tipo;
    v->valor = valor ? convertir_para_tipo(tipo, valor) : valor_por_defecto(tipo);
    v->ambito = ambito_runtime;
    v->siguiente = NULL;

    if (v->valor.clase == VAL_ARREGLO &&
        v->valor.tipo_elemento == TIPO_DESCONOCIDO &&
        es_tipo_arreglo(tipo))
        v->valor.tipo_elemento = tipo_elemento(tipo);

    if (!variables_runtime) variables_runtime = v;
    else variables_runtime_fin->siguiente = v;
    variables_runtime_fin = v;
    return 1;
}

int asignar_variable_runtime(const char* nombre, const Valor* valor) {
    VariableRuntime* v = buscar_variable_runtime(nombre);
    if (!v) return 0;

    Valor copia = convertir_para_tipo(v->tipo, valor);
    if (copia.clase == VAL_ARREGLO &&
        copia.tipo_elemento == TIPO_DESCONOCIDO &&
        es_tipo_arreglo(v->tipo))
        copia.tipo_elemento = tipo_elemento(v->tipo);

    valor_liberar(&v->valor);
    v->valor = copia;
    return 1;
}

int agregar_a_arreglo_runtime(const char* nombre, const Valor* valor, int linea) {
    VariableRuntime* v = buscar_variable_runtime(nombre);
    if (!v) {
        error_runtime(linea, "la variable '%s' no existe en ejecucion", nombre);
        return 0;
    }
    if (v->valor.clase != VAL_ARREGLO) {
        error_runtime(linea, "'%s' no es un arreglo", nombre);
        return 0;
    }
    valor_agregar(&v->valor, valor);
    return 1;
}

int quitar_de_arreglo_runtime(const char* nombre, int linea) {
    VariableRuntime* v = buscar_variable_runtime(nombre);
    if (!v) {
        error_runtime(linea, "la variable '%s' no existe en ejecucion", nombre);
        return 0;
    }
    if (v->valor.clase != VAL_ARREGLO) {
        error_runtime(linea, "'%s' no es un arreglo", nombre);
        return 0;
    }
    if (!valor_quitar(&v->valor)) {
        error_runtime(linea, "no se puede quitar de un arreglo vacio ('%s')", nombre);
        return 0;
    }
    return 1;
}

void entrar_ambito_runtime(void) {
    ambito_runtime++;
}

void salir_ambito_runtime(void) {
    VariableRuntime** actual = &variables_runtime;
    while (*actual) {
        VariableRuntime* v = *actual;
        if (v->ambito == ambito_runtime) {
            *actual = v->siguiente;
            if (variables_runtime_fin == v) variables_runtime_fin = NULL;
            liberar_variable(v);
        } else {
            actual = &v->siguiente;
        }
    }

    if (!variables_runtime) {
        variables_runtime_fin = NULL;
    } else if (!variables_runtime_fin) {
        variables_runtime_fin = variables_runtime;
        while (variables_runtime_fin->siguiente)
            variables_runtime_fin = variables_runtime_fin->siguiente;
    }

    ambito_runtime--;
}

static Sentencia* buscar_funcion(const char* nombre) {
    for (Sentencia* s = programa_inicio; s; s = s->siguiente)
        if (s->clase == SENT_FUNCION && strcmp(s->id, nombre) == 0)
            return s;
    return NULL;
}

static int ejecutar_condicional(const Sentencia* s) {
    Valor condicion = {0};
    if (!evaluar_expresion(s->valor, &condicion)) return 0;

    if (condicion.clase != VAL_VERACIDAD) {
        error_runtime(s->valor->linea, "la condicion de 'if' no es de tipo veracidad");
        valor_liberar(&condicion);
        return 0;
    }

    int resultado = condicion.booleano;
    valor_liberar(&condicion);

    entrar_ambito_runtime();
    int ok = ejecutar_lista(resultado ? s->cuerpo : s->alternativa);
    salir_ambito_runtime();
    return ok;
}

static int condicion_ciclo(const Sentencia* s, int* resultado) {
    Valor condicion = {0};
    if (!evaluar_expresion(s->valor, &condicion)) return 0;
    if (condicion.clase != VAL_VERACIDAD) {
        error_runtime(s->valor->linea, "la condicion del ciclo no es de tipo veracidad");
        valor_liberar(&condicion);
        return 0;
    }
    *resultado = condicion.booleano;
    valor_liberar(&condicion);
    return 1;
}

static int ejecutar_ciclo(const Sentencia* s) {
    if (s->clase == SENT_PARA) entrar_ambito_runtime();

    int ok = 1;
    if (s->clase == SENT_PARA && s->inicializacion)
        ok = ejecutar_sentencia(s->inicializacion);

    while (ok) {
        int continuar = 0;
        if (!condicion_ciclo(s, &continuar)) {
            ok = 0;
            break;
        }
        if (!continuar) break;

        entrar_ambito_runtime();
        ok = ejecutar_lista(s->cuerpo);
        salir_ambito_runtime();
        if (!ok) break;

        if (s->clase == SENT_PARA && s->actualizacion)
            ok = ejecutar_sentencia(s->actualizacion);
    }

    if (s->clase == SENT_PARA) salir_ambito_runtime();
    return ok;
}

static char* quitar_espacios(char* texto) {
    while (isspace((unsigned char)*texto)) texto++;
    char* fin = texto + strlen(texto);
    while (fin > texto && isspace((unsigned char)fin[-1])) *--fin = '\0';
    return texto;
}

static int ejecutar_lectura(const Sentencia* s) {
    VariableRuntime* variable = buscar_variable_runtime(s->id);
    if (!variable) {
        error_runtime(s->linea, "la variable '%s' no existe en ejecucion", s->id);
        return 0;
    }

    printf("> ");
    fflush(stdout);
    char* linea = NULL;
    size_t capacidad = 0;
    ssize_t leidos = getline(&linea, &capacidad, stdin);
    if (leidos < 0) {
        free(linea);
        error_runtime(s->linea, "no se pudo leer la entrada para '%s'", s->id);
        return 0;
    }

    linea[strcspn(linea, "\r\n")] = '\0';
    char* texto = copiar_cadena(linea);
    Valor entrada = {0};
    char* valor = quitar_espacios(linea);
    char* fin = NULL;
    errno = 0;
    switch (variable->tipo) {
        case TIPO_ENTERO: {
            long numero = strtol(valor, &fin, 10);
            while (fin && isspace((unsigned char)*fin)) fin++;
            if (errno || fin == valor || (fin && *fin) ||
                numero < INT_MIN || numero > INT_MAX) {
                error_runtime(s->linea, "entrada invalida: '%s' requiere un entero", s->id);
                free(texto);
                free(linea);
                return 0;
            }
            entrada = valor_entero((int)numero);
            break;
        }
        case TIPO_DECIMAL: {
            double numero = strtod(valor, &fin);
            while (fin && isspace((unsigned char)*fin)) fin++;
            if (errno || fin == valor || (fin && *fin) || !isfinite(numero)) {
                error_runtime(s->linea, "entrada invalida: '%s' requiere un numero decimal", s->id);
                free(texto);
                free(linea);
                return 0;
            }
            entrada = valor_decimal(numero);
            break;
        }
        case TIPO_MENSAJE:
            entrada = valor_texto(VAL_MENSAJE, texto);
            break;
        case TIPO_SIGNO:
            if (strlen(valor) != 1) {
                error_runtime(s->linea, "entrada invalida: '%s' requiere un solo caracter", s->id);
                free(texto);
                free(linea);
                return 0;
            }
            entrada = valor_texto(VAL_SIGNO, valor);
            break;
        case TIPO_VERACIDAD:
            if (strcmp(valor, "verdadero") == 0) entrada = valor_booleano(1);
            else if (strcmp(valor, "falso") == 0) entrada = valor_booleano(0);
            else {
                error_runtime(s->linea, "entrada invalida: '%s' requiere verdadero o falso", s->id);
                free(texto);
                free(linea);
                return 0;
            }
            break;
        default:
            free(texto);
            free(linea);
            error_runtime(s->linea, "tipo no valido para leer '%s'", s->id);
            return 0;
    }

    free(texto);
    free(linea);
    int ok = asignar_variable_runtime(s->id, &entrada);
    valor_liberar(&entrada);
    return ok;
}

static int profundidad_llamadas = 0;

static int ejecutar_llamada(const Sentencia* s) {
    Sentencia* funcion = buscar_funcion(s->id);
    if (!funcion) {
        error_runtime(s->linea, "la funcion '%s' no existe en ejecucion", s->id);
        return 0;
    }
    if (++profundidad_llamadas > 1000) {
        error_runtime(s->linea, "demasiadas llamadas anidadas a la funcion '%s'", s->id);
        profundidad_llamadas--;
        return 0;
    }

    entrar_ambito_runtime();
    int ok = ejecutar_lista(funcion->cuerpo);
    salir_ambito_runtime();
    profundidad_llamadas--;
    return ok;
}

int ejecutar_sentencia(const Sentencia* s) {
    switch (s->clase) {
        case SENT_DECLARACION: {
            Valor valor;
            if (s->valor) {
                if (!evaluar_expresion(s->valor, &valor)) return 0;
            } else {
                valor = valor_por_defecto(s->tipo);
            }
            int ok = declarar_variable_runtime(s->id, s->tipo, &valor);
            valor_liberar(&valor);
            return ok;
        }

        case SENT_ASIGNACION: {
            Valor valor = {0};
            if (!evaluar_expresion(s->valor, &valor)) return 0;
            int ok = asignar_variable_runtime(s->id, &valor);
            valor_liberar(&valor);
            if (!ok) {
                error_runtime(s->linea, "la variable '%s' no existe en ejecucion", s->id);
                return 0;
            }
            return 1;
        }

        case SENT_FUNCION:
            return 1;

        case SENT_LLAMADA:
            return ejecutar_llamada(s);

        case SENT_CONDICIONAL:
            return ejecutar_condicional(s);

        case SENT_PARA:
        case SENT_MIENTRAS:
            return ejecutar_ciclo(s);

        case SENT_LEER:
            return ejecutar_lectura(s);

        case SENT_MOSTRAR: {
            Valor valor = {0};
            if (!evaluar_expresion(s->valor, &valor)) return 0;
            valor_imprimir(&valor);
            printf("\n");
            valor_liberar(&valor);
            return 1;
        }

        case SENT_AGREGAR: {
            Valor valor = {0};
            if (!evaluar_expresion(s->valor, &valor)) return 0;
            int ok = agregar_a_arreglo_runtime(s->id, &valor, s->linea);
            valor_liberar(&valor);
            return ok;
        }

        case SENT_QUITAR:
            return quitar_de_arreglo_runtime(s->id, s->linea);
    }

    error_runtime(s->linea, "sentencia no soportada en ejecucion");
    return 0;
}

int ejecutar_lista(const Sentencia* lista) {
    for (const Sentencia* s = lista; s; s = s->siguiente)
        if (!ejecutar_sentencia(s)) return 0;
    return 1;
}
