# Makefile para compilar e rodar brokerMQQT.c

# ==== Config ====
CC       := gcc
CFLAGS   := -O2 -Wall -Wextra
LDFLAGS  :=
SRC      := broker.c
BIN      := broker
PORT     ?= 1883

# ==== Targets ====
.PHONY: run build clean debug

# default: compila e já roda
run: build
	@echo ">> Executando ./$(BIN) $(PORT)"
	@./$(BIN) $(PORT)

build: $(BIN)

$(BIN): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(BIN) $(LDFLAGS)

clean:
	@rm -f $(BIN)

# compila com símbolos de debug e roda com gdb (opcional)
debug:
	$(CC) -g -O0 -Wall -Wextra $(SRC) -o $(BIN) $(LDFLAGS)
	gdb --quiet --args ./$(BIN) $(PORT)
