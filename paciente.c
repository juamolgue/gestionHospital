
#include "comun.h"

/* Estados de las señales recibidas */
#define SENAL_ATENDIDO  1
#define SENAL_TIMEOUT   2
#define SENAL_INICIO    4

volatile sig_atomic_t senales_recibidas = 0;

/* Manejador de señales */
void manejador_senales(int sig) {
    if (sig == SIGUSR1) {
        senales_recibidas |= SENAL_ATENDIDO;
    } else if (sig == SIGALRM) {
        senales_recibidas |= SENAL_TIMEOUT;
    } else if (sig == SIGUSR2) {
        senales_recibidas |= SENAL_INICIO;
    }
}



int main(int argc, char *argv[]) {

    if (argc < 3) {
        fprintf(stderr,
                "Uso: %s <gravedad (1=Critico, 2=Urgente, 3=Leve)> <sintoma>\n",
                argv[0]);
        exit(EXIT_FAILURE);
    }

    int gravedad = atoi(argv[1]);

    if (gravedad < PRIO_CRITICO || gravedad > PRIO_LEVE) {
        gravedad = PRIO_LEVE;
    }

    /* Configurar señales */
    struct sigaction act;
    act.sa_handler = manejador_senales;
    act.sa_flags = 0;
    sigemptyset(&act.sa_mask);

    sigaction(SIGUSR1, &act, NULL);
    sigaction(SIGUSR2, &act, NULL);
    sigaction(SIGALRM, &act, NULL);


    /* Abrir semáforo */
    sem_t *mutex = sem_open(SEM_MUTEX, 0);

    if (mutex == SEM_FAILED) {
        perror("[PACIENTE] Error abriendo semáforo");
        exit(EXIT_FAILURE);
    }

    /* Acceder a memoria compartida */
    key_t clave_shm = ftok(RUTA_FTOK, PROJ_SHM);
    int shmid = shmget(clave_shm, sizeof(EstadoHospital), 0);

    if (shmid == -1) {
        perror("[PACIENTE] Error accediendo a memoria compartida");
        sem_close(mutex);
        exit(EXIT_FAILURE);
    }

    EstadoHospital *hospital = shmat(shmid, NULL, 0);

    if (hospital == (void *) -1) {
        perror("[PACIENTE] Error asociando memoria compartida");
        sem_close(mutex);
        exit(EXIT_FAILURE);
    }

    /* Acceder a la cola de mensajes */
    key_t clave_msg = ftok(RUTA_FTOK, PROJ_MSG);
    int msqid = msgget(clave_msg, 0);

    if (msqid == -1) {
        perror("[PACIENTE] Error accediendo a cola de mensajes");
        shmdt(hospital);
        sem_close(mutex);
        exit(EXIT_FAILURE);
    }

    pid_t mi_pid = getpid();

    /* Registrar al paciente en memoria compartida */
    int posicion = -1;

    sem_wait(mutex);

    for (int i = 0; i < MAX_PACIENTES; i++) {
        if (hospital->pacientes[i].pid == 0) {
            posicion = i;
            hospital->pacientes[i].pid = mi_pid;
            hospital->pacientes[i].estado = ESPERANDO;
            hospital->pacientes_en_espera++;
            break;
        }
    }

    int esperando_ahora = hospital->pacientes_en_espera;

    sem_post(mutex);

    if (posicion == -1) {
        fprintf(stderr, "[PACIENTE] No hay espacio en el registro de pacientes.\n");
        shmdt(hospital);
        sem_close(mutex);
        exit(EXIT_FAILURE);
    }

    /* Preparar ficha de triaje */
    MensajePaciente msg;

    msg.mtype = gravedad;
    msg.pid_paciente = mi_pid;
    msg.gravedad = gravedad;

    strncpy(msg.sintoma, argv[2], MAX_TEXTO - 1);
    msg.sintoma[MAX_TEXTO - 1] = '\0';

    /* Enviar ficha a la cola */
    if (msgsnd(msqid, &msg,
               sizeof(MensajePaciente) - sizeof(long), 0) == -1) {

        perror("[PACIENTE] Error enviando ficha");

        sem_wait(mutex);

        hospital->pacientes[posicion].pid = 0;
        hospital->pacientes[posicion].estado = ESPERANDO;

        if (hospital->pacientes_en_espera > 0) {
            hospital->pacientes_en_espera--;
        }

        sem_post(mutex);

        shmdt(hospital);
        sem_close(mutex);
        exit(EXIT_FAILURE);
    }

    printf("[PACIENTE %d] Llega a urgencias (Gravedad: %d, Sintoma: '%s'). En sala: %d\n",
           mi_pid, gravedad, msg.sintoma, esperando_ahora);


    /* Esperar atención o timeout */
    alarm(15);

    int finalizado = 0;
    int atendido = 0;

    while (!finalizado) {

      /* El paciente ha recibido el alta */
      if (senales_recibidas & SENAL_ATENDIDO) {
	alarm(0);
	atendido = 1;
	finalizado = 1;
	continue;
      }

      /* El médico ha comenzado a atender al paciente */
      if (senales_recibidas & SENAL_INICIO) {
	alarm(0);
	senales_recibidas &= ~SENAL_INICIO;
      }

      /* Se ha agotado el tiempo de espera */
      if (senales_recibidas & SENAL_TIMEOUT) {

	alarm(0);

	sem_wait(mutex);

	int estado_actual = hospital->pacientes[posicion].estado;

	if (estado_actual == ESPERANDO) {

	  hospital->pacientes[posicion].estado = ABANDONADO;

	  if (hospital->pacientes_en_espera > 0) {
	    hospital->pacientes_en_espera--;
	  }

	  sem_post(mutex);

	  printf("[PACIENTE %d] ¡Tiempo agotado! Se marcha sin ser atendido.\n",
		 mi_pid);

	  finalizado = 1;

	} else {

	  sem_post(mutex);

	  if (estado_actual == ATENDIENDO) {
	    senales_recibidas &= ~SENAL_TIMEOUT;
	  } else if (estado_actual == ABANDONADO) {
	    finalizado = 1;
	  }
	}
      }

      /*
       * Comprobar periódicamente las señales.
       * Si llega una señal durante sleep(), este se interrumpe.
       */
      if (!finalizado) {
	sleep(1);
      }
    }

    /* Mostrar resultado si ha recibido atención */
    if (atendido) {
      printf("[PACIENTE %d] Ha sido atendido y recibe el alta. ¡Gracias!\n",
	     mi_pid);
    }


    /* Liberar recursos locales */
    shmdt(hospital);
    sem_close(mutex);

    return 0;
}
