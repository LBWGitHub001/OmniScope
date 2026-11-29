"""加锁的任务表。不规定进度、日志或 ping 结果的形状。"""

from __future__ import annotations

import threading


class JobBoard:
    """``job_id -> dict``。``get`` 返回浅拷贝；嵌套对象仍与表内共享。"""

    def __init__(self):
        self._lock = threading.Lock()
        self._jobs = {}

    def create(self, job_id, fields):
        """放入一条任务。

        @param job_id: 任务键。
        @param fields: 调用方自己的字段。
        @return: 刚写入内容的浅拷贝。
        """
        job = dict(fields)
        with self._lock:
            self._jobs[job_id] = job
            return dict(job)

    def get(self, job_id):
        """读一条任务。

        @param job_id: 任务键。
        @return: 浅拷贝；没有这条则为 ``None``。
        """
        with self._lock:
            job = self._jobs.get(job_id)
            return dict(job) if job else None

    def update(self, job_id, **fields):
        """合并字段。

        @param job_id: 任务键。
        @param fields: 要写入的键。
        @return: 更新后的浅拷贝；没有这条则为 ``None``。
        """
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return None
            job.update(fields)
            return dict(job)

    def apply(self, job_id, fn):
        """在锁内改一条任务，供追加 logs 或预览 JPEG。

        @param job_id: 任务键。
        @param fn: 接收原 dict，可就地修改。
        @return: ``fn`` 的返回值；没有这条则为 ``None``。
        """
        with self._lock:
            job = self._jobs.get(job_id)
            if job is None:
                return None
            return fn(job)
