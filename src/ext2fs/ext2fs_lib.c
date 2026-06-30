#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <ext2fs/ext2fs.h>

// ---------- Python I/O Functions ----------

static int
py_seek(PyObject *io, long offset)
{
    PyObject *res = PyObject_CallMethod(io, "seek", "l", offset);
    if (!res)
        return -1;

    Py_DECREF(res);
    return 0;
}

static int
py_read(PyObject *io, char* buffer, size_t length)
{
    PyObject *data = PyObject_CallMethod(io, "read", "l", (long)length);
    if (!data)
        return -1;

    if (!PyBytes_Check(data))
    {
        Py_DECREF(data);
        return -1;
    }

    memcpy(buffer, PyBytes_AsString(data), length);
    Py_DECREF(data);
    return 0;
}

// ----------- Python I/O Manager -----------

struct pyio_config {
    PyObject *fileobj;
};

static struct pyio_config *pending_config = NULL;

struct pyio_private_data {
    PyObject *fileobj;
};

io_manager pyio_manager;

static errcode_t
pyio_open(const char* name, int flags, io_channel *channel)
{
    io_channel io = NULL;
    struct pyio_private_data *data = NULL;
    errcode_t ret;

    if (!pending_config || !pending_config->fileobj)
        return EXT2_ET_BAD_DEVICE_NAME;

    ret = ext2fs_get_memzero(sizeof(struct struct_io_channel), &io);
    if (ret)
        return ret;

    ret = ext2fs_get_memzero(sizeof(struct pyio_private_data), &data);
    if (ret)
    {
        ext2fs_free_mem(&io);
        return ret;
    }

    Py_INCREF(pending_config->fileobj);
    data->fileobj = pending_config->fileobj;

    io->magic = EXT2_ET_MAGIC_IO_CHANNEL;
    io->manager = pyio_manager;
    io->name = strdup(name);
    // TODO Make block_size configurable
    io->block_size = 4096;
    io->private_data = data;
    io->refcount = 1;
    *channel = io;

    pending_config = NULL;

    return 0;
}

static errcode_t
pyio_close(io_channel channel)
{
    struct pyio_private_data *data = channel->private_data;

    if (--channel->refcount > 0)
        return 0;

    Py_DECREF(data->fileobj);

    if (channel->name != NULL)
        free(channel->name);

    ext2fs_free_mem(&channel);

    return 0;
}

static errcode_t
pyio_set_blksize(io_channel channel, int block_size)
{
    channel->block_size = block_size;
    return 0;
}

static errcode_t
pyio_read_blk64(io_channel channel, unsigned long long block, int count, void *buf)
{
    struct pyio_private_data *data = channel->private_data;
    PyObject *pyio_fileobj = data->fileobj;

    Py_INCREF(pyio_fileobj);
    size_t size;

    if (count < 0)
        size = -(size_t)count;
    else
        size = (size_t)count * (size_t)channel->block_size;

    long block_size = (long)channel->block_size;
    long offset = (long)block * block_size;

    if (py_seek(pyio_fileobj, offset) < 0)
        return EXT2_ET_SHORT_READ;
    if (py_read(pyio_fileobj, buf, size) < 0)
        return EXT2_ET_SHORT_READ;

    Py_DECREF(pyio_fileobj);

    return 0;
}

static errcode_t
pyio_read_blk(io_channel channel, unsigned long block, int count, void *buf)
{
    return pyio_read_blk64(channel, block, count, buf);
}

static struct struct_io_manager struct_pyio_manager = {
    .magic       = EXT2_ET_MAGIC_IO_MANAGER,
    .name        = "Python I/O Manager",
    .open        = pyio_open,
    .close       = pyio_close,
    .set_blksize = pyio_set_blksize,
    .read_blk    = pyio_read_blk,
    .read_blk64  = pyio_read_blk64,
};

io_manager pyio_manager = &struct_pyio_manager;

// ------------ ExtFs Object --------------

typedef struct {
    PyObject_HEAD
    PyObject *fileobj;
    ext2_filsys fs;
} ExtFsObject;

static void
ExtFs_dealloc(PyObject *op)
{
    ExtFsObject *self = (ExtFsObject *)op;
    ext2fs_close2(self->fs, 0);
    Py_XDECREF(self->fileobj);
    Py_TYPE(self)->tp_free(self);
}

static PyObject *
ExtFs_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
    ExtFsObject *self = (ExtFsObject *)type->tp_alloc(type, 0);
    if (self)
    {
        self->fileobj = Py_GetConstant(Py_CONSTANT_NONE);
        if (!self->fileobj)
        {
            Py_DECREF(self);
            // TODO Don't return NULL
            return NULL;
        }

    }

    return (PyObject *)self;
}

static PyObject *
ExtFs_open(PyObject *cls, PyObject *args)
{
    PyObject *fileobj;

    if (!PyArg_ParseTuple(args, "O", &fileobj))
        // TODO Don't return NULL
        return NULL;

    PyObject *rawio_base = (PyObject *)PyObject_GetAttrString(PyImport_ImportModule("io"), "RawIOBase");
    PyObject *bufferedio_base = (PyObject *)PyObject_GetAttrString(PyImport_ImportModule("io"), "BufferedIOBase");

    if (!PyObject_IsInstance(fileobj, rawio_base) && !PyObject_IsInstance(fileobj, bufferedio_base))
        // TODO Don't return NULL
        return NULL;

    PyObject *obj = PyObject_CallFunction(cls, NULL);
    if (!obj)
        // TODO Don't return NULL
        return NULL;

    ExtFsObject *instance = (ExtFsObject *)obj;
    Py_INCREF(fileobj);
    Py_XSETREF(instance->fileobj, fileobj);

    struct pyio_config config = {
        .fileobj = fileobj,
    };

    pending_config = &config;
    errcode_t ret;
    ret = ext2fs_open2("pyio", NULL, EXT2_FLAG_SOFTSUPP_FEATURES, 0, 0, pyio_manager, &instance->fs);
    if (ret)
        // TODO Don't return NULL
        return NULL;

    return obj;
}

static PyMethodDef ExtFs_methods[] = {
    {
        "open",
        ExtFs_open,
        METH_VARARGS | METH_CLASS,
        "Open fileobj as filesystem"
    },
    {NULL}
};

static PyTypeObject ExtFsType = {
    .ob_base = PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_lib.ExtFs",
    .tp_doc = PyDoc_STR("Ext2/3/4 FileSystem Object"),
    .tp_basicsize = sizeof(ExtFsObject),
    .tp_itemsize = 0,
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE,
    .tp_new = ExtFs_new,
    .tp_dealloc = ExtFs_dealloc,
    .tp_methods = ExtFs_methods,
};

static int
ext2fs_lib_module_exec(PyObject *m)
{
  if (PyType_Ready(&ExtFsType) < 0)
      return -1;

  if (PyModule_AddObjectRef(m, "ExtFs", (PyObject *) &ExtFsType) < 0)
      return -1;

  return 0;
}

static PyModuleDef_Slot ext2fs_lib_module_slots[] = {
    {Py_mod_exec, ext2fs_lib_module_exec},
    {Py_mod_multiple_interpreters, Py_MOD_MULTIPLE_INTERPRETERS_NOT_SUPPORTED},
    {0, NULL}
};

static PyModuleDef ext2fs_lib_module = {
    .m_base = PyModuleDef_HEAD_INIT,
    .m_name = "_lib",
    .m_doc = "Private C Wrapper for libext2fs.",
    .m_size = 0,
    .m_slots = ext2fs_lib_module_slots,
};

PyMODINIT_FUNC
PyInit__lib(void)
{
    return PyModuleDef_Init(&ext2fs_lib_module);
}
