NetBoX - Aplicacao User (Redes de Computadores 2026/2027, Fase III)

Compilar:   make
Executar:   ./user -m peerport [-n DSIP] [-p DSport]

Comandos:
  login UID password       publish filename label    list
  logout                   remove filename           versions filename
  unregister               get filename [UID]        exit

get filename [UID]
  Sem UID: pede ao DS (VRS, TCP) os peers que partilham o ficheiro e tenta os
  disponiveis (AVL) por ordem, ignorando o proprio utilizador. Com UID: usa esse
  peer. Para cada peer faz WHR (UDP) para obter IP/porto, liga-se por TCP, envia
  GET e grava o ficheiro na diretoria atual (primeiro em filename.part, que e
  renomeado no fim, para nao estragar um ficheiro local se a transferencia falhar).

Concorrencia
  O ciclo principal usa select() sobre o teclado (stdin) e o socket TCP de escuta
  do peer. Cada pedido GET recebido e servido num processo filho (fork), por isso
  a aplicacao continua a aceitar comandos e varios peers podem descarregar ao mesmo
  tempo. O teclado e lido com read() para que o select() veja todos os dados.

Organizacao
  main/       ciclo principal com select()
  args/       argumentos da linha de comandos
  validate/   validacao de UID, password, porto, filename, label
  net/        UDP com o DS, TCP (pedido ao DS, ligacao, write_all, read_word)
  auth/       login, logout, unregister, exit
  resources/  publish, remove, list, versions
  p2p/        servidor de peer (GET/RGT) e comando get
