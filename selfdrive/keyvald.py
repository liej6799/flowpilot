import zmq
import threading
from cereal.messaging.utils import get_zmq_socket_path
from openpilot.common.params import Params


class ParamsServer:
    exit_event = threading.Event()
    threads = []
    ctx = None
    sock_get = None
    sock_put = None
    sock_del = None
    params = None

    @staticmethod
    def put_thread(exit_event):
        while not exit_event.is_set():
            key, val = ParamsServer.sock_put.recv_multipart()
            ParamsServer.params.put(key, val)
            ParamsServer.sock_put.send(b"1")

    @staticmethod
    def get_thread(exit_event):
        while not exit_event.is_set():
            key = ParamsServer.sock_get.recv()
            data = ParamsServer.params.get(key)
            ParamsServer.sock_get.send(data if data is not None else b"")

    @staticmethod
    def delete_thread(exit_event):
        while not exit_event.is_set():
            key = ParamsServer.sock_del.recv()
            ParamsServer.params.remove(key)
            ParamsServer.sock_del.send(b"1")

    @staticmethod
    def start():
        ParamsServer.exit_event.clear()
        if ParamsServer.threads:
            return
        ParamsServer.ctx = zmq.Context()
        ParamsServer.sock_get = ParamsServer.ctx.socket(zmq.REP)
        ParamsServer.sock_get.bind(get_zmq_socket_path("6001"))  # get socket
        ParamsServer.sock_put = ParamsServer.ctx.socket(zmq.REP)
        ParamsServer.sock_put.bind(get_zmq_socket_path("6002"))  # put socket
        ParamsServer.sock_del = ParamsServer.ctx.socket(zmq.REP)
        ParamsServer.sock_del.bind(get_zmq_socket_path("6003"))  # del socket
        ParamsServer.params = Params()

        ParamsServer.threads.append(threading.Thread(target=ParamsServer.put_thread, args=(ParamsServer.exit_event,), daemon=True))
        ParamsServer.threads.append(threading.Thread(target=ParamsServer.get_thread, args=(ParamsServer.exit_event,), daemon=True))
        ParamsServer.threads.append(threading.Thread(target=ParamsServer.delete_thread, args=(ParamsServer.exit_event,), daemon=True))

        for thread in ParamsServer.threads:
            thread.start()

    @staticmethod
    def stop():
        ParamsServer.exit_event.set()
        ParamsServer.threads.clear()

    @staticmethod
    def wait():
        for thread in ParamsServer.threads:
            thread.join()


def main():
    try:
        ParamsServer.start()
        ParamsServer.wait()
    except KeyboardInterrupt:
        ParamsServer.stop()


if __name__ == "__main__":
    main()
