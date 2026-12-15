/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * Спільний заголовок драйвера lab13_ring і програми lab13ctl: номери
 * команд ioctl і структура статистики. Його включають і модуль ядра, і
 * програма в просторі користувача, тому лише типи з <linux/types.h>.
 */
#ifndef LAB13_IOCTL_H
#define LAB13_IOCTL_H

#include <linux/ioctl.h>
#include <linux/types.h>

/* Вільний «магічний» байт за Documentation/userspace-api/ioctl/ioctl-number.rst. */
#define LAB13_IOC_MAGIC 0xBB

struct lab13_stats {
	__u64 bytes_read;	/* скільки байтів віддали читачам */
	__u64 bytes_written;	/* скільки байтів прийняли від письменників */
	__u32 reads_blocked;	/* скільки разів читач засинав на порожньому буфері */
	__u32 writes_blocked;	/* скільки разів письменник засинав на повному */
	__u32 used;		/* байтів у буфері зараз */
	__u32 size;		/* розмір буфера */
	__u32 opens;		/* скільки файлів зараз відкрито */
	__u32 minor;		/* молодший номер пристрою */
};

/* Очистити буфер; дані зникають, статистика лишається. */
#define LAB13_IOC_CLEAR		_IO(LAB13_IOC_MAGIC, 1)
/* Прочитати статистику: ядро пише в struct lab13_stats за вказівником. */
#define LAB13_IOC_GET_STATS	_IOR(LAB13_IOC_MAGIC, 2, struct lab13_stats)
/* Новий розмір буфера, 16 Б … 1 МіБ; лише коли буфер порожній. */
#define LAB13_IOC_RESIZE	_IOW(LAB13_IOC_MAGIC, 3, __u32)

#endif
