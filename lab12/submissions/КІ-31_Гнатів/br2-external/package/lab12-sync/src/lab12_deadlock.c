// SPDX-License-Identifier: GPL-2.0-only
/*
 * lab12_deadlock — переказ між двома рахунками і три класичні помилки
 * синхронізації. Режими 1–3 НЕ завантажуйте на своїй машині: лише в QEMU,
 * запущеному з -snapshot.
 *
 * Кожен рахунок має свій м'ютекс. Переказ блокує обидва рахунки, щоб ніхто
 * не побачив гроші «в дорозі». Два потоки переказують зустрічно: A → B і B → A.
 *
 *   insmod lab12_deadlock.ko           — mode=0: перекази в порядку
 *                                        transfer_ordered(); сума зберігається,
 *                                        lockdep мовчить;
 *   insmod lab12_deadlock.ko mode=1    — один потік: A → B, потім B → A
 *                                        «наївно». Взаємоблокування немає,
 *                                        але lockdep бачить, що воно можливе;
 *   insmod lab12_deadlock.ko mode=2    — два потоки «наївно» і одночасно:
 *                                        справжнє взаємоблокування, потоки
 *                                        назавжди в стані D (khungtaskd);
 *   insmod lab12_deadlock.ko mode=3    — kmalloc(GFP_KERNEL) під спін-
 *                                        блокуванням: виділення може заснути,
 *                                        а спати тут не можна — «BUG: sleeping
 *                                        function called from invalid context».
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/list.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>

static int mode;
module_param(mode, int, 0444);
MODULE_PARM_DESC(mode, "0: ordered transfers, 1: lock-order inversion, 2: real deadlock, 3: sleep under a spinlock");

static int transfers = 1000;
module_param(transfers, int, 0444);
MODULE_PARM_DESC(transfers, "transfers per thread in mode 0 and 2");

struct account {
	int id;
	const char *name;
	long balance;
	struct mutex lock;
};

static struct account acc_a = { .id = 1, .name = "A", .balance = 1000 };
static struct account acc_b = { .id = 2, .name = "B", .balance = 1000 };

/* Наївний переказ: спершу блокуємо рахунок-джерело, потім рахунок-отримувач.
 * Пауза між двома захопленнями лише розширює вікно, у яке вклиниться
 * зустрічний переказ, — помилка є і без неї. */
static noinline void transfer_naive(struct account *from, struct account *to, long amount,
			   bool pause)
{
	mutex_lock(&from->lock);
	if (pause)
		msleep(1);
	mutex_lock(&to->lock);
	from->balance -= amount;
	to->balance += amount;
	mutex_unlock(&to->lock);
	mutex_unlock(&from->lock);
}

/*
 * Переказ без взаємоблокування: обидва рахунки блокуються в одному й тому
 * самому глобальному порядку (за id), хоч би в який бік ішли гроші.
 */
static noinline void transfer_ordered(struct account *from, struct account *to, long amount)
{
	struct account *first = (from->id < to->id) ? from : to;
	struct account *second = (from->id < to->id) ? to : from;
	mutex_lock(&first->lock); mutex_lock(&second->lock);
	from->balance -= amount; to->balance += amount;
	mutex_unlock(&second->lock); mutex_unlock(&first->lock);
}

struct job {
	struct account *from, *to;
	long amount;
	int naive;
	struct completion done;
};

static int transfer_thread(void *data)
{
	struct job *j = data;
	int i;

	for (i = 0; i < transfers; i++) {
		if (j->naive)
			transfer_naive(j->from, j->to, j->amount, true);
		else
			transfer_ordered(j->from, j->to, j->amount);
		if (kthread_should_stop())
			break;
	}
	complete(&j->done);
	return 0;
}

static struct job jobs[2];

static int start_pair(int naive)
{
	struct task_struct *t;
	int i;

	/* A → B по 2, B → A по 1: після n переказів A = 1000 - n, B = 1000 + n. */
	jobs[0] = (struct job){ .from = &acc_a, .to = &acc_b, .amount = 2, .naive = naive };
	jobs[1] = (struct job){ .from = &acc_b, .to = &acc_a, .amount = 1, .naive = naive };
	for (i = 0; i < 2; i++) {
		init_completion(&jobs[i].done);
		t = kthread_run(transfer_thread, &jobs[i], "lab12/%s%s",
				jobs[i].from->name, jobs[i].to->name);
		if (IS_ERR(t))
			return PTR_ERR(t);
	}
	return 0;
}

/* Журнал подій: список під спін-блокуванням (mode=3). */
struct note {
	struct list_head node;
	char text[32];
};
static LIST_HEAD(journal);
static DEFINE_SPINLOCK(journal_lock);

static int __init lab12_deadlock_init(void)
{
	struct note *n;
	int err;

	/* Два окремі виклики mutex_init — два різні класи блокувань для lockdep. */
	mutex_init(&acc_a.lock);
	mutex_init(&acc_b.lock);

	switch (mode) {
	case 0:
		err = start_pair(0);
		if (err)
			return err;
		wait_for_completion(&jobs[0].done);
		wait_for_completion(&jobs[1].done);
		pr_info("mode=0: %d transfers each way, A=%ld B=%ld sum=%ld\n",
			transfers, acc_a.balance, acc_b.balance,
			acc_a.balance + acc_b.balance);
		return 0;
	case 1:
		pr_info("mode=1: A->B, then B->A, one thread, no pause\n");
		transfer_naive(&acc_a, &acc_b, 1, false);
		transfer_naive(&acc_b, &acc_a, 1, false);
		pr_info("mode=1: done, A=%ld B=%ld\n", acc_a.balance, acc_b.balance);
		return 0;
	case 2:
		pr_info("mode=2: two threads, A->B and B->A at once\n");
		err = start_pair(1);
		if (err)
			return err;
		/* Потоки, найпевніше, ніколи не закінчать: модуль не можна
		 * вивантажувати, поки вони тримають його код. */
		__module_get(THIS_MODULE);
		return 0;
	case 3:
		pr_info("mode=3: kmalloc(GFP_KERNEL) under a spinlock\n");
		spin_lock(&journal_lock);
		/* Помилка: з GFP_KERNEL виділення може заснути, доки ядро
		 * звільняє пам'ять, а під спін-блокуванням спати не можна.
		 * Правильно: виділити до spin_lock або взяти GFP_ATOMIC. */
		n = kmalloc(sizeof(*n), GFP_KERNEL);
		if (n) {
			strscpy(n->text, "mode=3");
			list_add(&n->node, &journal);
		}
		spin_unlock(&journal_lock);
		pr_info("mode=3: survived this time, but see the BUG above\n");
		return 0;
	default:
		return -EINVAL;
	}
}

static void __exit lab12_deadlock_exit(void)
{
	struct note *n, *tmp;

	list_for_each_entry_safe(n, tmp, &journal, node) {
		list_del(&n->node);
		kfree(n);
	}
	pr_info("unloaded\n");
}

module_init(lab12_deadlock_init);
module_exit(lab12_deadlock_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("LAB12");
MODULE_DESCRIPTION("LAB12: lock ordering, deadlock and sleeping in atomic context");
