/* main.c - Programa principal del compilador Nova */
#include <stdio.h>
#include <string.h>
#include "ast.h"
#include "lexer.h"
#include "parser.h"
#include "runtime.h"
#include "semantico.h"
#include "tabla_simbolos.h"
#include "lsp.h"

extern FILE* yyin;

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--lsp") == 0)
        return ejecutar_servidor_lsp(argv[0]);

    int modo_revision = argc == 3 && strcmp(argv[1], "--check") == 0;
    if ((!modo_revision && argc != 2) || (modo_revision && argc != 3)) {
        printf("Uso: %s [--check] programa.nv\n", argv[0]);
        return 2;
    }

    const char* archivo = argv[modo_revision ? 2 : 1];
    yyin = fopen(archivo, "r");
    if (!yyin) { printf("No se pudo abrir '%s'\n", archivo); return 2; }

    if (!modo_revision) printf("=== NOVA: compilando %s ===\n\n", archivo);

    /* 1) Analisis lexico + sintactico (construye el AST) */
    if (!modo_revision) printf("--- ANALISIS LEXICO Y SINTACTICO ---\n");
    yyparse();
    fclose(yyin);
    if (errores_lexicos + errores_sintacticos > 0) {
        if (!modo_revision)
            printf("\nCompilacion detenida: %d error(es) lexico(s), %d error(es) sintactico(s).\n",
                   errores_lexicos, errores_sintacticos);
        return 1;
    }
    if (!modo_revision) printf("OK: el programa cumple la gramatica de Nova.\n\n");

    /* 2) Analisis semantico (llena la tabla de simbolos y anota tipos en el AST) */
    analizar_semantica();

    int n = total_errores_semanticos();
    if (modo_revision) {
        for (int i = 0; i < n; i++) printf("%s\n", error_semantico(i));
        return n > 0 ? 1 : 0;
    }

    /* 3) AST */
    printf("--- AST (arbol) ---\n");
    imprimir_arbol();
    printf("\n--- AST (tabla) ---\n");
    imprimir_tabla_ast();

    /* 4) Resultado semantico */
    printf("\n--- ANALISIS SEMANTICO ---\n");
    if (n == 0) printf("OK: sin errores semanticos.\n");
    else for (int i = 0; i < n; i++) printf("%s\n", error_semantico(i));

    /* 5) Tabla de simbolos */
    printf("\n--- TABLA DE SIMBOLOS ---\n");
    imprimir_tabla_simbolos();

    if (n > 0) { printf("\nCompilacion con %d error(es) semantico(s).\n", n); return 1; }

    /* 6) Ejecucion: solo si no hubo errores lexicos, sintacticos ni semanticos */
    printf("\n--- EJECUCION ---\n");
    if (!ejecutar_programa(programa_inicio)) {
        printf("\nEjecucion con errores.\n");
        return 1;
    }

    printf("\nCompilacion y ejecucion exitosas.\n");
    return 0;
}
